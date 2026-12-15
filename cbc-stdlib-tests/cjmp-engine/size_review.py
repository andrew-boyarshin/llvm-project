#!/usr/bin/env python3
"""Measurements behind agents/39-cjmp-engine-size.md (section "Review of the conclusions", appendix B).

Every number the review quotes comes from one of these sub-commands; none of them modifies a library.

  size_review.py sections  LIB [LIB...]            sections of 4 KiB and up (llvm-readelf -S)
  size_review.py image     LIB                     CBC image by category, names by family, exported methods
  size_review.py tokens    LIB                     what renaming the non-exported method names to short tokens saves
  size_review.py pairs     MAP_CBC NATIVE_UNSTRIPPED   per-function code size, CBC against native, by name
  size_review.py compress  CBC_LIB [ORIG_LIB]      deflate-6 size of the whole file and of each part, in file order
  size_review.py visibility COMPDB                 -fvisibility flags per compile command (aarch64 Android)
  size_review.py icf       LIB                     method code objects that are byte-identical to another one (what --icf=all would fold)

Environment (defaults are the layout of doc 38):
  CBC_ENGINE   checkout of cbc-engine (tools/cbc_stats.py, output/linux_x86_64/tools/isa-scan/isa-scan)
  LLVM_BIN     directory with llvm-readelf and llvm-nm (default: ../../build-install-release/bin of this repository)

Run it with `python3 -I size_review.py ...` so that nothing is imported from the current directory.
"""
import collections
import json
import os
import re
import statistics
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

MIB = 1048576
HERE = Path(__file__).resolve().parent
CBC_ENGINE = Path(os.environ.get("CBC_ENGINE", Path.home() / "dev" / "cbc-engine"))
LLVM_BIN = Path(os.environ.get("LLVM_BIN", HERE.parent.parent / "build-install-release" / "bin"))


def tool(name):
    return str(LLVM_BIN / name)


def load_stats():
    sys.path.insert(0, str(CBC_ENGINE / "tools"))
    import cbc_stats  # noqa: E402
    return cbc_stats


def walk(lib):
    """Walk the image of `lib`. cbc_stats refuses to finish while a byte is unlabeled (doc 39 A.2); the spans it
    recorded up to that point are what the tables need, so the hole error is swallowed."""
    cs = load_stats()
    isa = CBC_ENGINE / "output" / "linux_x86_64" / "tools" / "isa-scan" / "isa-scan"
    raw = Path(lib).read_bytes()
    cbc = cs.extract_cbc_bytes(raw)
    cbc = cbc[: cs.cbc_end_from_header(cbc)]
    fd, tmp = tempfile.mkstemp(suffix=".cbc")
    os.close(fd)
    Path(tmp).write_bytes(cbc)
    w = cs.Walker(cbc, isa, "e8", Path(tmp))
    try:
        w.walk()
    except cs.CbcStatsError as e:
        print("walk:", e, file=sys.stderr)
    finally:
        os.unlink(tmp)
    return cs, w, cbc


def method_defs(cs, w, cbc):
    """(name string pool offset, flags) of every method definition."""
    out = []
    for s in w.rmap.spans:
        if s.label.startswith("method definitions/"):
            c = cs.Cursor(cbc, s.start)
            name = c.u32()
            c.u32()
            c.u8()
            c.uleb()
            out.append((name, c.u16()))
    return out


def dynsym_functions(lib):
    out = subprocess.check_output([tool("llvm-readelf"), "--dyn-syms", "-W", str(lib)], text=True)
    names = set()
    for line in out.splitlines():
        p = line.split()
        if len(p) >= 8 and p[3] == "FUNC" and p[6] != "UND":
            names.add(p[7].split("@")[0])
    return names


def uleb_len(n):
    k = 1
    while n >= 128:
        n >>= 7
        k += 1
    return k


def is_mangled(t):
    return t.startswith(("_Z", "_R"))


# ---------------------------------------------------------------- sections
def cmd_sections(libs):
    for lib in libs:
        print("==", lib)
        out = subprocess.check_output([tool("llvm-readelf"), "-S", "-W", lib], text=True)
        for line in out.splitlines():
            m = re.match(r"\s*\[\s*\d+\]\s+(\S+)\s+(\S+)\s+\S+\s+\S+\s+([0-9a-f]+)", line)
            if m and int(m.group(3), 16) >= 4096:
                sz = int(m.group(3), 16)
                print(f"  {m.group(1):22s} {m.group(2):10s} {sz:10d} {sz / MIB:7.2f}")


# ---------------------------------------------------------------- image
def cmd_image(lib):
    cs, w, cbc = walk(lib)
    tot = collections.Counter()
    for s in w.rmap.spans:
        tot[cs._summary_path(s.label)] += s.end - s.start
    top = collections.Counter()
    for k, v in tot.items():
        top[k[0]] += v
    print(f"logical image {len(cbc)} bytes ({len(cbc) / MIB:.2f} MiB), labelled {w.rmap.covered()}")
    for k, v in top.most_common(6):
        print(f"  {k:24s} {v:10d} {v / MIB:7.2f}")
    for k, v in sorted(tot.items(), key=lambda x: -x[1]):
        if k[0] == "method code":
            print(f"    method code / {k[1]:12s} {v:10d} {v / MIB:7.2f}")
    strings = collections.Counter()
    fam = collections.Counter()
    for pool_rel, t in w.string_cache.items():
        # cbc_stats decodes with errors="replace": re-encoding the text of a binary blob inflates it (4.13 -> 4.65 MiB
        # in doc 39 before its review). The payload length is the ULEB at the start of the string object.
        b = cs.Cursor(cbc, w.file_of(pool_rel)).uleb()
        if is_mangled(t):
            strings["mangled names"] += b
            if t.startswith(("_ZNSt", "_ZNKSt", "_ZSt", "_ZNVSt")):
                fam["libc++ (starts with _ZNSt..)"] += b
            elif t.startswith(("_ZN5Keels", "_ZNK5Keels")):
                fam["Keels"] += b
            else:
                fam["other"] += b
        elif len(t) > 8000 or "\0" in t:
            strings["binary blobs"] += b
        else:
            strings["other text"] += b
    for k, v in strings.items():
        print(f"  strings: {k:16s} {v / MIB:7.2f} MiB")
    for k, v in fam.items():
        print(f"    mangled names, {k:28s} {v / MIB:7.2f} MiB")
    defs = method_defs(cs, w, cbc)
    exported = sum(1 for _, f in defs if f & 0x8000)
    dyn = dynsym_functions(lib)
    print(f"method definitions {len(defs)}, EXPORTED flag {exported} (= trampolines), "
          f"defined functions in .dynsym {len(dyn)}")


# ---------------------------------------------------------------- tokens
def cmd_tokens(lib):
    cs, w, cbc = walk(lib)
    dyn = dynsym_functions(lib)
    names = []
    for off, _ in method_defs(cs, w, cbc):
        t = w.string_cache.get(off)
        if t is not None:
            names.append(t)
    now = sum(uleb_len(len(t)) + len(t.encode()) for t in names)
    keep = [t for t in names if t in dyn or t in ("__cbc_lib_start", "main")]
    kept = sum(uleb_len(len(t)) + len(t.encode()) for t in keep)
    rest = len(names) - len(keep)
    tok = rest * 5  # one length byte, '.', three base-62 digits
    print(f"{len(names)} method names, {now / MIB:.2f} MiB as strings (with length prefix)")
    print(f"keep {len(keep)} names ({kept / MIB:.2f} MiB); {rest} tokens x 5 bytes = {tok / MIB:.2f} MiB")
    print(f"saving {(now - kept - tok) / MIB:.2f} MiB, names after {(kept + tok) / MIB:.2f} MiB")


# ---------------------------------------------------------------- pairs
# libc++ ABI tags: the NDK 28 libc++ (LLVM 19) writes B8nn190000 / B8ne190000, the CBC libc++ (LLVM 24) B11n240000qn17,
# B11n240000qe17, B11n240000qe26. The length that follows the B is checked, so an identifier is not cut.
ABI_TAG = re.compile(r"B(\d+)((?:nn|ne)190000|n\d{6}q[ne]\d+)")


def norm(n):
    n = ABI_TAG.sub(lambda m: "" if len(m.group(2)) == int(m.group(1)) else m.group(0), n)
    n = n.replace("6__ndk1", "3__1")  # NDK libc++ inline namespace against the CBC libc++
    return re.sub(r"\.llvm\.\d+", "", n)


def cmd_pairs(map_cbc, native):
    out = subprocess.check_output([tool("llvm-nm"), "-S", "--defined-only", native], text=True)
    nat = {}
    for line in out.splitlines():
        p = line.split(None, 3)
        if len(p) == 4 and p[2] in "TtWw":
            nat.setdefault(p[3], int(p[1], 16))
    cbc = {}
    for line in open(map_cbc):
        if line.startswith("#"):
            continue
        p = line.split(None, 2)
        if len(p) >= 2:
            cbc[p[1]] = int(p[0])
    print(f"native text symbols (unique names) {len(nat)}, {sum(nat.values()) / MIB:.2f} MiB (aliases counted per name)")
    print(f"CBC methods {len(cbc)}, {sum(cbc.values()) / MIB:.2f} MiB of code bytes")
    exact = [n for n in cbc if n in nat]
    r = sorted(cbc[n] / nat[n] for n in exact if nat[n])
    print(f"exact name: {len(exact)} pairs, weighted ratio {sum(cbc[n] for n in exact) / sum(nat[n] for n in exact):.3f}, "
          f"median {statistics.median(r):.2f}, p90 {r[int(.9 * len(r))]:.2f}")
    print(f"native names with an ABI tag {sum(1 for n in nat if ABI_TAG.search(n))}, CBC names with one "
          f"{sum(1 for n in cbc if ABI_TAG.search(n))}; with __ndk1: native {sum('__ndk1' in n for n in nat)}, "
          f"CBC {sum('__ndk1' in n for n in cbc)}")
    nn = collections.defaultdict(list)
    for n, s in nat.items():
        nn[norm(n)].append(s)
    pairs = [(n, cbc[n], nn[norm(n)][0]) for n in cbc if norm(n) in nn]
    r = sorted(c / m for _, c, m in pairs if m)
    print(f"normalised (ABI tag, __ndk1, .llvm.N): {len(pairs)} pairs, weighted ratio "
          f"{sum(c for _, c, _ in pairs) / sum(m for _, _, m in pairs):.3f}, median {statistics.median(r):.2f}, "
          f"p90 {r[int(.9 * len(r))]:.2f}")
    buckets = collections.defaultdict(lambda: [0, 0, 0])
    edges = [(32, "<32"), (64, "32-64"), (128, "64-128"), (256, "128-256"), (1024, "256-1k"), (1 << 40, ">=1k")]
    for _, c, m in pairs:
        k = next(i for i, (e, _) in enumerate(edges) if m < e)
        buckets[k][0] += 1
        buckets[k][1] += c
        buckets[k][2] += m
    for k in sorted(buckets):
        n, c, m = buckets[k]
        print(f"  native size {edges[k][1]:8s} {n:6d} pairs  mean CBC {c / n:7.1f}  native {m / n:7.1f}  ratio {c / m:.2f}")
    unp = [n for n in cbc if norm(n) not in nn]
    only = set(nn) - {norm(n) for n in cbc}
    print(f"unpaired CBC methods {len(unp)} = {sum(cbc[n] for n in unp) / MIB:.2f} MiB; "
          f"native-only names {len(only)} = {sum(nn[k][0] for k in only) / MIB:.2f} MiB")

    def family(n):
        if n.startswith("__cbc_image_init"):
            return "__cbc_image_init"
        if "3__1" in n or "6__ndk1" in n:
            return "libc++"
        if "5Keels" in n:
            return "Keels"
        return "other C++" if n.startswith("_Z") else "C"

    for side, d in (("CBC", cbc), ("native", nat)):
        c = collections.Counter()
        k = collections.Counter()
        for n, s in d.items():
            c[family(n)] += s
            k[family(n)] += 1
        print(f"  by family, {side}: " + ", ".join(f"{f} {k[f]} / {c[f] / MIB:.2f} MiB" for f in sorted(c)))


# ---------------------------------------------------------------- compress
def sections_of(path):
    out = subprocess.check_output([tool("llvm-readelf"), "-S", "-W", path], text=True)
    for line in out.splitlines():
        m = re.match(r"\s*\[\s*\d+\]\s+(\S+)\s+(\S+)\s+\S+\s+([0-9a-f]+)\s+([0-9a-f]+)", line)
        if m and m.group(2) != "NOBITS":
            yield m.group(1), int(m.group(3), 16), int(m.group(4), 16)


def cmd_compress(cbc_lib, orig_lib=None):
    z = lambda b: len(zlib.compress(b, 6))
    raw = Path(cbc_lib).read_bytes()
    print(f"CBC library: raw {len(raw) / MIB:.2f} MiB, deflate-6 {z(raw) / MIB:.2f} MiB")
    cs, w, cbc = walk(cbc_lib)
    cls = {}
    for pool_rel, t in w.string_cache.items():
        cls[w.file_of(pool_rel)] = "names" if is_mangled(t) else ("blob" if len(t) > 8000 or "\0" in t else "text")
    parts = collections.defaultdict(list)
    for s in sorted(w.rmap.spans, key=lambda x: x.start):  # file order: locality matters a lot for deflate
        p = cs._summary_path(s.label)
        k = "strings: " + cls.get(s.start, "names") if p[0] == "strings" else (
            "code: " + p[1] if p[0] == "method code" else p[0])
        parts[k].append(cbc[s.start:s.end])
    print(f"  {'image part':26s} {'raw MiB':>8s} {'deflate-6':>10s}")
    for k, v in sorted(parts.items(), key=lambda kv: -sum(map(len, kv[1]))):
        data = b"".join(v)
        if len(data) > 20000:
            print(f"  {k:26s} {len(data) / MIB:8.2f} {z(data) / MIB:10.2f}")
    for name, off, size in sections_of(cbc_lib):
        if name == ".cbc.tramp":
            print(f"  {'.cbc.tramp (ELF)':26s} {size / MIB:8.2f} {z(raw[off:off + size]) / MIB:10.2f}")
    if orig_lib:
        ob = Path(orig_lib).read_bytes()
        print(f"original: raw {len(ob) / MIB:.2f} MiB, deflate-6 {z(ob) / MIB:.2f} MiB")
        for name, off, size in sections_of(orig_lib):
            if size >= 100000:
                print(f"  {name:26s} {size / MIB:8.2f} {z(ob[off:off + size]) / MIB:10.2f}")


# ---------------------------------------------------------------- icf
def cmd_icf(lib):
    cs, w, cbc = walk(lib)
    per = collections.defaultdict(dict)
    for s in w.rmap.spans:
        parts = s.label.split("/")
        if parts[0] == "method code" and len(parts) >= 3:
            per[parts[1]][parts[2]] = cbc[s.start:s.end]
    order = ("prologue", "instructions", "exceptions", "gc maps", "stack maps")
    blobs = {k: b"".join(d[x] for x in order if x in d) for k, d in per.items()}
    groups = collections.defaultdict(list)
    for k in sorted(blobs, key=lambda k: int(k) if k.isdigit() else 0):  # file order
        groups[blobs[k]].append(k)
    dup = sum(len(v) - 1 for v in groups.values() if len(v) > 1)
    saved = sum((len(v) - 1) * len(b) for b, v in groups.items() if len(v) > 1)
    total = sum(len(b) for b in blobs.values())
    print(f"{len(blobs)} code objects, {total / MIB:.2f} MiB; byte-identical to another: {dup} methods, "
          f"{saved / MIB:.2f} MiB ({len(groups)} distinct)")
    seen = set()
    full, folded = [], []
    for k in sorted(blobs, key=lambda k: int(k) if k.isdigit() else 0):
        full.append(blobs[k])
        if blobs[k] not in seen:
            seen.add(blobs[k])
            folded.append(blobs[k])
    zf, zd = len(zlib.compress(b"".join(full), 6)), len(zlib.compress(b"".join(folded), 6))
    print(f"deflate-6 of the code objects in file order: {zf / MIB:.2f} -> {zd / MIB:.2f} MiB (-{(zf - zd) / MIB:.2f})")
    top = sorted(((len(v), len(b)) for b, v in groups.items() if len(v) > 1), key=lambda t: -t[0] * t[1])[:5]
    print("largest groups (copies, bytes of one code object):", top)
    print("duplicates among code objects under 64 bytes:",
          sum(len(v) - 1 for b, v in groups.items() if len(v) > 1 and len(b) < 64))


# ---------------------------------------------------------------- visibility
def cmd_visibility(compdb):
    n = 0
    per = collections.Counter()
    for e in json.load(open(compdb)):
        cmd = e.get("command") or ""
        if "aarch64-linux-android" not in cmd:
            continue
        n += 1
        per[tuple(sorted({t for t in cmd.split() if t.startswith("-fvisibility")})) or ("(neither)",)] += 1
    print(n, "aarch64 Android commands (counted per command, not per flag occurrence)")
    for k, v in per.most_common():
        print(f"  {v:5d}  {' '.join(k)}")


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 1
    cmd, args = argv[1], argv[2:]
    table = {"sections": cmd_sections, "image": cmd_image, "tokens": cmd_tokens, "pairs": cmd_pairs,
             "compress": cmd_compress, "visibility": cmd_visibility, "icf": cmd_icf}
    if cmd not in table:
        print(__doc__)
        return 1
    if cmd == "sections":
        table[cmd](args)
    else:
        table[cmd](*args)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
