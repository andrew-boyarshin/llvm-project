"""Categorise every use of the CBC opcodes that average more than 4 bytes.
usage: python3 -I insts_classify.py insts.tsv out.txt   (agents/39-cjmp-engine-size.md, sections 7.2 and 7.3)
The tables of out.txt give, per opcode, the share of each usage pattern; the dump is that of -cbc-print-instructions."""
import sys, collections as C
path, outp = sys.argv[1], sys.argv[2]
VOL = ['IR%d' % i for i in range(1, 11)] + ['IRACC']
ARG = ['IR%d' % i for i in range(1, 10)]
def meet(a, b):
    out = {}
    for k in a.keys() & b.keys():
        x, y = a[k], b[k]
        if x == y: out[k] = x
        elif x[0] == y[0]: out[k] = (x[0], None)
        else: out[k] = ('mixed', None)
    for k in a.keys() ^ b.keys(): out[k] = ('mixed', None)
    return out
def step(st, op, o):
    if op == 'LEA_IMAGE': st[o[0]] = ('img', 0); st[o[1]] = ('other', None)
    elif op == 'LEA_FRAME': st[o[0]] = ('frame', int(o[1]))
    elif op == 'ADD64ri':
        v = st.get(o[1], ('other', None))
        if v[0] == 'img': st[o[0]] = ('global', None)
        elif v[0] == 'frame': st[o[0]] = ('frame', None)
        elif v[0] == 'global': st[o[0]] = ('global', None)
        else: st[o[0]] = ('ptr+', None)
    elif op == 'MOV64rr': st[o[0]] = st.get(o[1], ('other', None))
    elif op == 'MOV64ri': st[o[0]] = ('const', int(o[1]))
    elif op == 'LD_FNPTR':
        for x in o:
            if x.startswith('IR'): st[x] = ('fnptr', None)
    elif op == 'STU64': st['s' + o[1]] = st.get(o[0], ('other', None))
    elif op == 'LDU64': st[o[0]] = st.get('s' + o[1], ('other', None))
    elif op in ('CALL', 'CALL_INDIRECT'):
        for r in VOL: st[r] = ('other', None)
        st['IR1'] = ('callres', None); st['IR2'] = ('callres', None)
    elif op.startswith('LDRAW') and not op.startswith('LDRAWF'):
        b = st.get(o[1], ('other', None))[0]
        st[o[0]] = ('loaded-global', None) if b in ('img', 'global') else ('loaded', None)
    elif o and o[0].startswith('IR') and not op.startswith(('STRAW', 'ATOMIC_ST', 'BCC', 'JMP', 'RET', 'FRET')):
        st[o[0]] = ('other', None)
def readfuncs(f):
    name = None; blocks = []
    for line in f:
        t = line.rstrip('\n').split('\t')
        k = t[0]
        if k == 'I': blocks[-1][2].append((int(t[1]), t[2], t[3:]))
        elif k == 'B': blocks.append((int(t[1]), [int(x) for x in t[2].split(',') if x], []))
        else:
            if name is not None: yield name, blocks
            name = t[1]; blocks = []
    if name is not None: yield name, blocks
def uses_of(insts, i, reg):
    """roles in which the value defined at insts[i] in `reg` is used before reg is redefined, within the block"""
    roles = []; regs = {reg}
    for size, op, o in insts[i+1:]:
        if op in ('CALL', 'CALL_INDIRECT'):
            if regs & set(ARG): roles.append('call-arg')
            if op == 'CALL_INDIRECT' and o and o[0] in regs: roles.append('call-target')
            regs -= set(VOL)
        elif op.startswith('LDRAW'):
            if o[1] in regs: roles.append('load-base')
            regs.discard(o[0])
        elif op.startswith('STRAW'):
            if o[1] in regs: roles.append('store-base')
            if o[0] in regs: roles.append('stored-value')
        elif op == 'STU64':
            if o[0] in regs: roles.append('spilled')
        elif op == 'MOV64rr':
            if o[1] in regs: regs.add(o[0])
            else: regs.discard(o[0])
        elif op in ('BCC64', 'BCC32'):
            if o[1] in regs or o[2] in regs: roles.append('compare')
        elif op in ('RET',):
            if 'IR1' in regs: roles.append('returned')
        else:
            srcs = o[1:]
            if any(s in regs for s in srcs): roles.append('arith:' + op)
            if o and o[0] in regs: regs.discard(o[0])
        if not regs: break
    else:
        if not roles: roles.append('live-out')
    return roles
cat = C.defaultdict(lambda: [0, 0])      # (opcode, category) -> [count, bytes]
ex = {}
def add(op, c, size, name=None):
    e = cat[(op, c)]; e[0] += 1; e[1] += size
    if name and (op, c) not in ex: ex[(op, c)] = name
lea_disp = C.Counter(); lea_use = C.Counter(); lea_pair = C.Counter()
misc = C.Counter(); init = C.defaultdict(lambda: [0, 0])
total = [0, 0]
def role_of(roles):
    s = set(roles)
    if not s: return 'unused in block'
    if s <= {'load-base', 'store-base'}: return 'only a load/store base' + (' (1 use)' if len(roles) == 1 else ' (several)')
    if s == {'call-arg'}: return 'call argument'
    if 'call-arg' in s: return 'call argument + other'
    if s == {'live-out'}: return 'used in a later block'
    if s == {'stored-value'}: return 'stored to memory'
    if s == {'spilled'}: return 'spilled'
    if 'call-target' in s: return 'indirect call target'
    if s == {'compare'}: return 'compared'
    if s == {'returned'}: return 'returned'
    return 'other mix'
for name, blocks in readfuncs(open(path)):
    if name.startswith('__cbc_image_init'):
        for _, _, insts in blocks:
            for size, op, o in insts:
                init[op][0] += 1; init[op][1] += size
        continue
    preds = C.defaultdict(list); byid = {}
    for b, succ, insts in blocks:
        byid[b] = insts
        for s in succ: preds[s].append(b)
    out = {}; inn = {}
    order = [b for b, _, _ in blocks]
    entry = {r: ('param', None) for r in ARG}; entry['IR10'] = ('stackargs', None)
    for it in range(4):
        changed = False
        for idx, b in enumerate(order):
            ps = [out[p] for p in preds[b] if p in out]
            if idx == 0: st = dict(entry)
            elif ps:
                st = dict(ps[0])
                for q in ps[1:]: st = meet(st, q)
            else: st = {}
            inn[b] = dict(st)
            for size, op, o in byid[b]: step(st, op, o)
            if out.get(b) != st: out[b] = st; changed = True
        if not changed: break
    retblocks = {b for b, _, insts in blocks if insts and insts[-1][1] in ('RET', 'FRET') and len(insts) <= 4
                 and all(x[1] in ('MOV64rr', 'MOV64ri', 'RET', 'FRET', 'FMOV64rr', 'FMOV64i') for x in insts)}
    ninst = sum(len(i) for _, _, i in blocks)
    for b, succ, insts in blocks:
        st = inn[b]
        for i, (size, op, o) in enumerate(insts):
            total[0] += 1; total[1] += size
            if op == 'CALL':
                callee = o[0][1:]
                rest = insts[i+1:]
                tail = False
                j = 0
                while j < len(rest) and rest[j][1] in ('MOV64rr', 'MOV64ri', 'FMOV64rr'): j += 1
                if j < len(rest) and rest[j][1] in ('RET', 'FRET'): tail = True
                elif j < len(rest) and rest[j][1] == 'JMP' and int(rest[j][2][0][2:]) in retblocks: tail = True
                elif not rest and len(succ) == 1 and succ[0] in retblocks: tail = True
                stack = int(o[-1]) if len(o) > 1 else 0
                if callee.startswith('__cbc_'): c = 'CBC runtime helper (__cbc_*)'
                elif callee in ('memcpy', 'memset', 'memmove', 'memcmp', 'strlen', 'bcmp'): c = 'libc memory/string function'
                elif tail: c = 'tail position (native uses b)'
                elif stack: c = 'with stack arguments'
                else: c = 'ordinary, register arguments only'
                add(op, c, size, name); misc['call nargs %s' % min(int(o[1]), 9)] += 1
                k = i - 1; mv = 0
                while k >= 0 and insts[k][1] in ('MOV64rr', 'MOV64ri', 'FMOV64rr') and insts[k][2][0] in ARG + ['FR%d' % q for q in range(8)]:
                    mv += insts[k][0]; k -= 1
                misc['bytes of moves directly before call.c'] += mv
            elif op == 'LD_FNPTR':
                d = next(x for x in o if x.startswith('IR'))
                add(op, role_of(uses_of(insts, i, d)), size, name)
            elif op == 'LEA_FRAME':
                disp = int(o[1]); lea_disp[disp] += 1
                roles = uses_of(insts, i, o[0]); c = role_of(roles); add(op, c, size, name)
            elif op in ('ADD64ri',):
                v = st.get(o[1], ('other', None))[0]; imm = int(o[2]); r = role_of(uses_of(insts, i, o[0]))
                if v == 'img': c = 'address of a global (image base + offset); ' + r
                elif v == 'frame': c = 'address inside a local (frame + offset); ' + r
                elif v == 'global': c = 'offset from a global address; ' + r
                elif o[0] == o[1] and abs(imm) <= 16: c = 'in-place bump by <=16 (induction variable)'
                elif v in ('param', 'loaded', 'loaded-global', 'callres', 'ptr+') and imm > 0: c = 'field address (pointer + offset); ' + r
                elif imm < 0: c = 'subtract a constant'
                else: c = 'other add; ' + r
                add(op, c, size, name); misc['add64 size %d' % size] += 1
            elif op.startswith(('LDRAW', 'STRAW')):
                base = st.get(o[1], ('other', None))[0]; disp = int(o[2])
                if base == 'img': bk = 'global, base = image'
                elif base == 'global': bk = 'global, base = computed global address'
                elif base == 'frame': bk = 'local variable, base = lea.frame'
                elif base == 'stackargs': bk = 'incoming stack argument'
                elif base == 'param': bk = 'through a pointer parameter'
                elif base == 'loaded': bk = 'through a loaded pointer'
                elif base == 'loaded-global': bk = 'through a pointer loaded from a global'
                elif base == 'callres': bk = 'through a call result'
                elif base == 'ptr+': bk = 'through a computed field address'
                elif base == 'mixed': bk = 'through a pointer merged from several paths'
                else: bk = 'through another computed pointer'
                if size <= 4: dk = 'disp < 1 KiB (4 bytes)'
                elif size == 5: dk = 'disp 1 KiB..128 KiB (5 bytes)'
                else: dk = 'disp >= 128 KiB (6+ bytes)'
                add(op, bk + '; ' + dk, size, name)
                if op.startswith('STRAW') and op in ('STRAW64',) and st.get(o[0], ('other',))[0] == 'const' and st[o[0]][1] == 0:
                    misc['STRAW64 of constant zero'] += 1
            elif op in ('AND64ri', 'AND32ri'):
                m = int(o[2]); nxt = insts[i+1][1] if i+1 < len(insts) else ''
                u = uses_of(insts, i, o[0])
                names = {0xff: 'zero-extend i8 (mask 0xff)', 0xffff: 'zero-extend i16 (mask 0xffff)', 0xffffffff: 'zero-extend i32 (mask 0xffffffff)', 1: 'bool / lowest bit (mask 1)'}
                if m in names: c = names[m]
                elif m > 0 and m & (m - 1) == 0: c = 'single-bit test'
                elif m < 0: c = 'clear low bits or a field (negative mask)'
                else: c = 'other mask'
                if nxt in ('BCC64', 'BCC32') and o[0] in insts[i+1][2][1:3]: c += '; feeds compare-and-branch'
                add(op, c, size, name)
            elif op == 'ADD32ri':
                imm = int(o[2])
                c = 'in-place +-1' if o[0] == o[1] and abs(imm) == 1 else 'add small constant' if 0 < imm < 1024 else 'subtract small constant' if -1024 < imm < 0 else 'add large constant'
                add(op, c, size, name)
            elif op in ('MUL64ri', 'MUL32ri'):
                m = int(o[2]); add(op, 'power of two' if m > 0 and m & (m - 1) == 0 else 'element size / other constant <= 4096' if 0 < m <= 4096 else 'large constant (hash, reciprocal)', size, name)
            elif op in ('FMOV64i', 'FMOV32i'):
                import struct
                raw = int(o[1]); fv = struct.unpack('<d', struct.pack('<Q', raw & (2**64-1)))[0] if op == 'FMOV64i' else struct.unpack('<f', struct.pack('<I', raw & (2**32-1)))[0]
                def fmov8(x):
                    import math
                    if x == 0 or not math.isfinite(x): return False
                    mnt, e = math.frexp(abs(x)); mnt *= 2; e -= 1
                    return -3 <= e <= 4 and (mnt * 16) == int(mnt * 16)
                c = 'zero' if fv == 0 else 'fits AArch64 fmov #imm8' if fmov8(fv) else 'needs a literal on AArch64'
                add(op, c, size, name)
            elif op == 'BCCF':
                add(op, 'float compare and branch', size, name)
            step(st, op, o)
W = open(outp, 'w')
def p(*a): print(*a, file=W)
p('instructions outside __cbc_image_init*: %d, %d bytes (%.2f MiB)' % (total[0], total[1], total[1]/2**20))
ops = C.defaultdict(lambda: [0, 0])
for (op, c), (n, b) in cat.items(): ops[op][0] += n; ops[op][1] += b
for op, (n, b) in sorted(ops.items(), key=lambda x: -x[1][1]):
    p('\n== %s  count %d  %.3f MiB  avg %.2f' % (op, n, b/2**20, b/n))
    rows = sorted(((c, v) for (o_, c), v in cat.items() if o_ == op), key=lambda x: -x[1][1])
    for c, (cn, cb) in rows:
        if cb < b * 0.004: continue
        p('  %-78s %7d %5.1f%% %7.3f MiB  avg %.2f   e.g. %s' % (c, cn, 100*cb/b, cb/2**20, cb/cn, ex.get((op, c), '')[:90]))
p('\n== LEA_FRAME displacement')
tot = sum(lea_disp.values())
edges = [(0, 0), (1, 15), (16, 63), (64, 127), (128, 255), (256, 511), (512, 1023), (1024, 2047), (2048, 4095), (4096, 16383), (16384, 1 << 31)]
for lo, hi in edges:
    n = sum(v for k, v in lea_disp.items() if lo <= k <= hi)
    p('  %6d..%-6d %7d  %5.1f%%' % (lo, hi if hi < 1 << 31 else 0, n, 100*n/tot))
p('  negative: %d' % sum(v for k, v in lea_disp.items() if k < 0))
for m in (8, 16):
    n = sum(v for k, v in lea_disp.items() if k % m == 0); p('  multiple of %d: %.1f%%' % (m, 100*n/tot))
p('  most common:', lea_disp.most_common(12))
p('  max', max(lea_disp), ' distinct', len(lea_disp))
from math import ceil
def sleb_size(v):
    n = 1
    while not (-64 <= v < 64): v >>= 7; n += 1
    return n
def uleb_size(v):
    n = 1
    while v >= 128: v >>= 7; n += 1
    return n
now = 6 * tot
a = sum((2 + uleb_size(k)) * v for k, v in lea_disp.items())
b_ = sum((2 + uleb_size(k // 8)) * v if k % 8 == 0 else (2 + uleb_size(k)) * v for k, v in lea_disp.items())
c_ = sum((2 + sleb_size(k >> 4)) * v for k, v in lea_disp.items())
p('  bytes now %d; ULEB displacement %d; ULEB of disp/8 %d; nibble+SLEB (like loads) %d' % (now, a, b_, c_))
p('\n== misc'); [p('  %-50s %d' % kv) for kv in sorted(misc.items())]
p('\n== __cbc_image_init* by opcode')
for op, (n, b) in sorted(init.items(), key=lambda x: -x[1][1]): p('  %-14s %7d %8d bytes  avg %.2f' % (op, n, b, b/n))
