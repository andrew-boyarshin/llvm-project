#!/usr/bin/env python3
"""Derive the link set of libkeels_android.so from the engine's own native GN build.

usage: make_linkset.py <out/keels dir> <keels_compdb.json> <llvm-ar> [ninja target] > linkset.json

The direct inputs of the shared-library link edge are object files and static libraries (thin archives). Archives are
expanded with `llvm-ar t`; archives that live outside the build directory (the NDK's libunwind.a, builtins) are skipped, the
CBC link brings its own runtime. The result is {"objs": [compdb index...], "miss": [object paths without a compdb entry]},
the format link.sh reads. A member of an archive is matched to a compile command by file name and, if several match, by the longest common directory with the archive.
"""
import json, os, subprocess, sys

out_dir, compdb_path, ar = sys.argv[1:4]
target = sys.argv[4] if len(sys.argv) > 4 else 'aosp_clang_arm64_release/arkui/keels/libkeels_android.so'
compdb = json.load(open(compdb_path))
by_output = {}
for i, e in enumerate(compdb):
    if '--target=aarch64-linux-android' in e['command']:
        by_output[os.path.normpath(e['output'])] = i

q = subprocess.run(['ninja', '-t', 'query', target], cwd=out_dir, capture_output=True, text=True, check=True).stdout
inputs, section = [], None
for line in q.splitlines():
    s = line.strip()
    if s.endswith(':') and not line.startswith('  '):
        continue
    if s.startswith('input:'):
        section = 'input'; continue
    if s.startswith('outputs:'):
        break
    if section == 'input' and s and not s.startswith(('|', '||')):
        inputs.append(s)

objs, miss, seen = [], [], set()
by_base = {}
for o, i in by_output.items():
    by_base.setdefault(os.path.basename(o), []).append(o)

def add(path):
    path = os.path.normpath(path)
    if path in seen:
        return
    seen.add(path)
    if path in by_output:
        objs.append(by_output[path])
    else:
        miss.append(path)

def common(a, b):
    n = 0
    for x, y in zip(a.split(os.sep), b.split(os.sep)):
        if x != y:
            break
        n += 1
    return n

abs_out = os.path.abspath(out_dir)
for p in inputs:
    if p.endswith('.o'):
        add(p)
    elif p.endswith('.a'):
        full = os.path.abspath(os.path.join(out_dir, p))
        if not full.startswith(abs_out + os.sep):
            continue                         # NDK libraries
        names = subprocess.run([ar, 't', full], capture_output=True, text=True, check=True).stdout.split()
        archive_dir = os.path.dirname(os.path.normpath(p))
        for m in names:
            if os.path.isabs(m):                 # thin archive: the member is a path
                add(os.path.relpath(m, abs_out))
                continue
            # archives are not thin: a member is a bare file name; take the not yet used object of that name whose
            # directory shares the most path components with the archive's directory
            cands = [c for c in by_base.get(m, []) if c not in seen]
            if not cands:
                miss.append(os.path.join(archive_dir, m) + ' (member of ' + p + ')')
                continue
            stem = os.path.basename(p)[:-2]
            stem = stem[3:] if stem.startswith('lib') else stem
            add(max(cands, key=lambda c: (common(os.path.dirname(c), archive_dir),
                                          os.path.basename(os.path.dirname(c)) == stem)))
print(json.dumps({'objs': objs, 'miss': miss}))
print(f'{len(objs)} objects, {len(miss)} without a compile command', file=sys.stderr)
