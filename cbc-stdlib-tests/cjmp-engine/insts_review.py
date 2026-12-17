#!/usr/bin/env python3
"""Measurements over the instruction and global dumps of a CBC link (agents/39-cjmp-engine-size.md, sections 5 to 8, 10).

The dumps come from the link of the library (cbc-stdlib-tests/cjmp-engine/link.sh) with
  -Wl,-mllvm=-cbc-print-instructions=insts.tsv  -Wl,-mllvm=-cbc-print-globals=globals.tsv
Nothing here changes a library. Counts are of the instructions as generated, one line per instruction:
  F <method> | B <block> <successors> | I <size> <opcode> <operands...>

  insts_review.py ops      INSTS            instruction count and bytes per opcode; LEA_FRAME displacements and what a variable-length one costs
  insts_review.py patterns INSTS            load/store pairs, bit-test branches, compare-with-constant branches, calls before returns,
                                            what the register moves are for, instructions that do nothing
  insts_review.py callrank INSTS            what callee operands would cost if callees were numbered by use count
  insts_review.py globals  INSTS GLOBALS    image-relative accesses and what ordering the globals by use would save
  insts_review.py short    INSTS            how many instructions have an operand that fits a shorter form (small scaled displacement,
                                            small immediate, one-byte branch offset) and what one byte each would save
  insts_review.py half     INSTS            halfword loads and stores, which are sequences of byte accesses (the instruction set has no 16-bit access)
  insts_review.py outline  INSTS OUT        writes OUT.tok and OUT.nocall.tok for outline_estimate.cpp (upper bound for a machine outliner)

Run it with `python3 -I insts_review.py ...`.
"""
import bisect
import collections
import sys

MIB = 1048576
VOL = ['IR%d' % i for i in range(1, 11)] + ['IRACC']
MEM = ('LDRAW8', 'LDRAW16', 'LDRAW32', 'LDRAW64', 'LDRAWF32', 'LDRAWF64',
       'STRAW8', 'STRAW16', 'STRAW32', 'STRAW64', 'STRAWF32', 'STRAWF64')
NODEF = ('STRAW', 'ATOMIC_ST', 'BCC', 'JMP', 'RET', 'FRET', 'STU')
BRANCH = ('CALL', 'CALL_INDIRECT', 'JMP', 'BCC32', 'BCC64', 'BCCF', 'RET', 'FRET', 'SWITCH', 'JMP_INDIRECT')


def sleb_len(v):
    k = 1
    while not -64 <= v < 64:
        v >>= 7
        k += 1
    return k


def uleb_len(v):
    k = 1
    while v >= 128:
        v >>= 7
        k += 1
    return k


def methods(path):
    """list of methods; a method is a list of lines, each ['I', size, opcode, operands...] or ['B', id, ...]"""
    out = []
    cur = None
    for line in open(path):
        c = line[0]
        if c == 'F':
            cur = []
            out.append(cur)
        elif c == 'I':
            p = line.rstrip('\n').split('\t')
            p[1] = int(p[1])
            cur.append(p)
        elif c == 'B':
            cur.append(line.rstrip('\n').split('\t'))
    return out


def cmd_ops(insts):
    cnt = collections.Counter()
    by = collections.Counter()
    disp = []
    for line in open(insts):
        if line[0] != 'I':
            continue
        p = line.rstrip('\n').split('\t')
        cnt[p[2]] += 1
        by[p[2]] += int(p[1])
        if p[2] == 'LEA_FRAME':
            disp.append(int(p[4]))
    tot = sum(by.values())
    print(f'{sum(cnt.values())} instructions, {tot} bytes = {tot / MIB:.3f} MiB, {tot / sum(cnt.values()):.2f} bytes on average')
    print(f'{"opcode":16s} {"count":>9s} {"MiB":>7s} {"avg":>6s}')
    for op, b in by.most_common(45):
        print(f'{op:16s} {cnt[op]:9d} {b / MIB:7.3f} {b / cnt[op]:6.2f}')
    n = len(disp)
    print(f'\nLEA_FRAME: {n}, {6 * n} bytes')
    edges = [0, 1, 16, 64, 128, 256, 512, 1024, 2048, 4096, 16384, 1 << 30]
    names = ['0', '1-15', '16-63', '64-127', '128-255', '256-511', '512-1023', '1024-2047', '2048-4095', '4096-16383', '>=16384']
    h = collections.Counter(bisect.bisect_right(edges, d) - 1 for d in disp)
    for i, nm in enumerate(names):
        print(f'  {nm:11s} {h[i]:8d} {100 * h[i] / n:5.1f} %')
    print(f'  multiples of 8: {100 * sum(d % 8 == 0 for d in disp) / n:.1f} %, of 16: {100 * sum(d % 16 == 0 for d in disp) / n:.1f} %, '
          f'max {max(disp)}, negative {sum(d < 0 for d in disp)}')
    today = 6 * n
    for title, size in (('ULEB displacement', lambda d: 2 + uleb_len(d)),
                        ('ULEB of displacement / 8, raw otherwise', lambda d: 2 + uleb_len(d // 8) if d % 8 == 0 else 6),
                        ('4 bits + SLEB, as loads and stores encode theirs', lambda d: 2 + sleb_len(d >> 4))):
        e = sum(size(d) for d in disp)
        print(f'  {title}: {e} bytes, saves {(today - e) / MIB:.3f} MiB')


def cmd_patterns(insts):
    fs = methods(insts)

    def regs(i):
        return [x for x in i[3:] if x.startswith(('IR', 'FR'))]

    # load and store pairs: adjacent (within a window), same base, displacements 8 apart; a pair form of 5 bytes saves 3
    def pairs(opn):
        n = 0
        for f in fs:
            used = set()
            ins = [i for i in f if i[0] == 'I']
            for a_i, a in enumerate(ins):
                if a_i in used or a[2] != opn:
                    continue
                for b_i in range(a_i + 1, min(len(ins), a_i + 5)):
                    b = ins[b_i]
                    if b_i in used:
                        continue
                    if b[2] == opn and b[4] == a[4] and abs(int(b[5]) - int(a[5])) == 8 \
                            and (a[3] != b[3] or opn.startswith('ST')) \
                            and not (opn.startswith('LD') and (a[3] == a[4] or a[3] == b[3])):
                        ok = True
                        for c in ins[a_i + 1:b_i]:
                            if c[2] in BRANCH or c[2].startswith(('LDRAW', 'STRAW', 'LDU', 'STU', 'ATOMIC')):
                                ok = False
                            elif opn.startswith('ST'):
                                if c[3] in (a[4], a[3], b[3]):
                                    ok = False
                            elif set(regs(c)) & {a[3], b[3], a[4]}:
                                ok = False
                        if ok:
                            n += 1
                            used.update((a_i, b_i))
                            break
                    if b[2] in BRANCH:
                        break
        return n
    pl, ps = pairs('LDRAW64'), pairs('STRAW64')
    print(f'load pairs {pl}, store pairs {ps}: a 5-byte pair form saves {3 * (pl + ps) / MIB:.3f} MiB')

    # bit tests: AND with a power of two directly followed by a branch on the result against the zero register
    n = sav = 0
    for f in fs:
        ins = [i for i in f if i[0] == 'I']
        for a, b in zip(ins, ins[1:]):
            if a[2] in ('AND64ri', 'AND32ri') and b[2] in ('BCC64', 'BCC32'):
                m = int(a[5])
                if m > 0 and (m & (m - 1)) == 0 and a[3] in b[4:7] and 'IRZ' in b[4:7]:
                    n += 1
                    sav += a[1] + b[1] - 4
    print(f'AND with a single bit + branch: {n}, a 4-byte bit-test branch saves {sav / MIB:.3f} MiB')

    # compare with a constant loaded just before
    n = movb = newb = 0
    for f in fs:
        for i, a in enumerate(f):
            if a[0] != 'I' or a[2] not in ('BCC32', 'BCC64'):
                continue
            r1, r2 = a[4], a[5]
            for k in range(i - 1, max(i - 4, -1), -1):
                b = f[k]
                if b[0] != 'I' or b[2] in ('CALL', 'CALL_INDIRECT', 'JMP'):
                    break
                if b[2] == 'MOV64ri' and b[3] in (r1, r2) and b[3] != 'IRZ':
                    n += 1
                    movb += b[1]
                    newb += sleb_len(int(b[4]))
                    break
    print(f'branch comparing with a constant set up just before: {n}; fusing the constant into the branch saves {(movb - newb) / MIB:.3f} MiB (upper bound)')

    tc = sum(1 for f in fs for a, b in zip(f, f[1:]) if a[0] == 'I' and b[0] == 'I' and a[2] == 'CALL' and b[2] == 'RET')
    print(f'call directly followed by ret: {tc}; a tail-call opcode saves {2 * tc / MIB:.3f} MiB (the classification of doc 39 counts tail positions across blocks)')

    # register moves
    cat = collections.Counter()
    n = 0
    for f in fs:
        ins = [i for i in f if i[0] == 'I']
        for i, a in enumerate(ins):
            if a[2] != 'MOV64rr':
                continue
            n += 1
            d, s = a[3], a[4]
            nxt = ins[i + 1] if i + 1 < len(ins) else None
            prv = ins[i - 1] if i else None
            if d == s:
                k = 'no-op: the register moved onto itself'
            elif i < 4 and s in ('IR1', 'IR2', 'IR3', 'IR4', 'IR5', 'IR6') and d not in ('IR1', 'IR2', 'IR3', 'IR4', 'IR5', 'IR6'):
                k = 'parameter moved out of its argument register at entry'
            elif d == 'IR1' and nxt and nxt[2] == 'RET':
                k = 'result placed in IR1 before ret'
            elif d in VOL[:10] and any(x[2] in ('CALL', 'CALL_INDIRECT') for x in ins[i + 1:i + 8]):
                k = 'argument set-up before a call'
            elif prv and prv[2] in ('CALL', 'CALL_INDIRECT') and s == 'IR1':
                k = 'call result moved out of IR1'
            else:
                k = 'other copy'
            cat[k] += 1
    print(f'\nregister moves (MOV64rr): {n}, {2 * n / MIB:.3f} MiB')
    for k, v in cat.most_common():
        print(f'  {k:62s} {v:8d} {2 * v / MIB:6.3f} MiB {100 * v / n:5.1f} %')

    # instructions without effect
    c = collections.Counter()
    for f in fs:
        lastdef = {}
        for a in f:
            if a[0] != 'I':
                continue
            op, o = a[2], a[3:]
            if op in ('MOV64rr', 'FMOV64rr') and o[0] == o[1]:
                c['self move ' + op] += 1
            if op in ('AND64ri', 'AND32ri') and len(o) > 2:
                m = int(o[2])
                d = lastdef.get(o[1])
                if (m == 255 and d == 'LDRAW8') or (m == 65535 and d == 'LDRAW16') or (m == 0xffffffff and d == 'LDRAW32'):
                    c['mask of the width the load just zero-extended'] += 1
            if o and o[0].startswith(('IR', 'FR')) and not op.startswith(NODEF):
                lastdef[o[0]] = op
            if op in ('CALL', 'CALL_INDIRECT'):
                for r in VOL:
                    lastdef[r] = 'CALL'
    print('\ninstructions that do nothing:')
    for k, v in c.items():
        print(f'  {k:50s} {v:8d} ({"2" if "self" in k else "4"} bytes each)')


def cmd_callrank(insts):
    ref = collections.Counter()
    for line in open(insts):
        if line[0] != 'I':
            continue
        p = line.rstrip('\n').split('\t')
        if p[2] == 'CALL':
            ref[p[3]] += 1
        elif p[2] == 'LD_FNPTR':
            ref[next(x for x in p[3:] if x.startswith('@'))] += 1
    n = sum(ref.values())
    ranked = [c for _, c in ref.most_common()]
    total = sum(c * uleb_len(i) for i, c in enumerate(ranked))
    by = collections.Counter()
    for i, c in enumerate(ranked):
        by[uleb_len(i)] += c
    print(f'{n} callee operands, {len(ref)} distinct callees; most used: {ref.most_common(3)}')
    print(f'operands by ULEB length when callees are numbered by use: {dict(by)}')
    print(f'3-byte operands today: {3 * n} bytes; numbered by use: {total} bytes; saves {(3 * n - total) / MIB:.3f} MiB')


def cmd_globals(insts, globals_tsv):
    G = []
    for line in open(globals_tsv):
        off, size, al, init, const, link, name = line.rstrip('\n').split('\t')
        G.append((int(off), int(size), int(al), name))
    G.sort()
    offs = [g[0] for g in G]

    def find(d):
        i = bisect.bisect_right(offs, d) - 1
        return i if i >= 0 and d < G[i][0] + max(G[i][1], 1) else None

    def ilen(d):
        return 3 + sleb_len(d >> 4)
    acc = []
    img = set()
    nimg = 0
    for line in open(insts):
        c = line[0]
        if c == 'F':
            img = set()
            continue
        if c != 'I':
            continue
        p = line.rstrip('\n').split('\t')
        op, o = p[2], p[3:]
        if op == 'LEA_IMAGE':
            img.add(o[0])
            nimg += 1
        elif op in MEM and o[1] in img:
            acc.append((find(int(o[2])), int(o[2]), int(p[1])))
            if op.startswith('LD'):
                img.discard(o[0])
        elif op == 'ADD64ri' and o[1] in img:
            acc.append((find(int(o[2])), int(o[2]), int(p[1])))
            img.discard(o[0])
        elif op == 'MOV64rr':
            (img.add if o[1] in img else img.discard)(o[0])
        elif op in ('CALL', 'CALL_INDIRECT'):
            img.difference_update(VOL)
        elif o and o[0].startswith('IR') and not op.startswith(NODEF):
            img.discard(o[0])
    tot = sum(a[2] for a in acc)
    print(f'accesses relative to the image base: {len(acc)}, {tot} bytes = {tot / MIB:.3f} MiB; LEA_IMAGE: {nimg} x 3 bytes = {3 * nimg / MIB:.3f} MiB')
    print('lengths:', sorted(collections.Counter(a[2] for a in acc).items()))
    cnt = collections.Counter(a[0] for a in acc if a[0] is not None)
    size = {i: max(G[i][1], 1) for i in cnt}

    def total(new):
        return sum(a[2] if a[0] is None else ilen(new[a[0]] + a[1] - G[a[0]][0]) for a in acc)
    for title, key in (('by accesses per byte', lambda i: -cnt[i] / size[i]), ('by accesses', lambda i: -cnt[i])):
        order = sorted(cnt, key=key)
        new, pos = {}, 0
        for i in order:
            a = max(G[i][2], 1)
            pos = (pos + a - 1) // a * a
            new[i] = pos
            pos += size[i]
        for i in range(len(G)):
            if i not in new:
                a = max(G[i][2], 1)
                pos = (pos + a - 1) // a * a
                new[i] = pos
                pos += G[i][1]
        print(f'globals ordered {title}: saves {(tot - total(new)) / MIB:.3f} MiB')


def cmd_outline(insts, out):
    brk = ('JMP', 'BCC32', 'BCC64', 'BCCF', 'SWITCH', 'JMP_INDIRECT', 'LANDINGPAD', 'STACKRESTORE')
    for suffix, extra in (('.tok', ()), ('.nocall.tok', ('CALL', 'CALL_INDIRECT'))):
        ids, seen, seg, n, dup = {}, set(), 0, 0, 0
        with open(out + suffix, 'w') as w:
            for f in methods(insts):
                sig = hash(tuple(tuple(i[1:]) for i in f if i[0] == 'I'))
                if sig in seen:
                    dup += 1       # identical code objects are folded by --icf
                    continue
                seen.add(sig)
                seg += 1
                for i in f:
                    if i[0] == 'B':
                        seg += 1
                    elif i[2] in brk + extra or any(x.startswith('bb') for x in i[3:]):
                        seg += 1
                    else:
                        w.write(f'{seg} {i[1]} {ids.setdefault(" ".join(i[2:]), len(ids))}\n')
                        n += 1
                        if i[2] in ('RET', 'FRET'):
                            seg += 1
        print(f'{out + suffix}: {n} instructions, {dup} duplicate methods left out')
    print('then: c++ -O2 -o outline_estimate outline_estimate.cpp && ./outline_estimate OUT.tok 5 2 && ./outline_estimate OUT.nocall.tok 4 1')


SCALE = {'LDRAW8': 1, 'STRAW8': 1, 'LDRAW16': 2, 'STRAW16': 2, 'LDRAW32': 4, 'STRAW32': 4, 'LDRAWF32': 4, 'STRAWF32': 4,
         'LDRAW64': 8, 'STRAW64': 8, 'LDRAWF64': 8, 'STRAWF64': 8}
BINIMM = ('ADD64ri', 'ADD32ri', 'AND64ri', 'AND32ri', 'SHL64ri', 'SRL64ri', 'SRA64ri', 'SHL32ri', 'SRL32ri', 'SRA32ri',
          'MUL64ri', 'MUL32ri', 'OR64ri', 'OR32ri', 'XOR64ri', 'XOR32ri', 'SUB64ri')


def cmd_short(insts):
    mem = scaled = plain = 0
    binimm = binsmall = movsmall = 0
    br = collections.Counter()
    brfit = collections.Counter()
    for m in methods(insts):
        start = {}
        pos = 0
        items = []
        for a in m:
            if a[0] == 'B':
                start[a[1]] = pos
            else:
                pos += a[1]
                items.append((pos, a))
        for end, a in items:
            op = a[2]
            if op in SCALE:
                d = int(a[5])
                mem += 1
                plain += -16 <= d <= 15
                w = SCALE[op]
                scaled += d >= 0 and d % w == 0 and d // w <= 15
            elif op in BINIMM:
                binimm += 1
                binsmall += -16 <= int(a[5]) <= 15
            elif op == 'MOV64ri':
                v = int(a[4])
                movsmall += v != 0 and -16 <= v <= 15
            elif op in ('JMP', 'BCC32', 'BCC64', 'BCCF'):
                tgt = a[3] if op == 'JMP' else a[-1]
                t = tgt[2:] if tgt.startswith('bb') else None
                if t in start:
                    br[op] += 1
                    brfit[op] += -128 <= start[t] - end <= 127
    print(f'memory accesses {mem}: displacement in -16..15 for {plain} ({plain / MIB:.3f} MiB at one byte each); '
          f'a multiple of the access size and at most 15 times it for {scaled} ({scaled / MIB:.3f} MiB)')
    print(f'immediate operations {binimm}: immediate in -16..15 for {binsmall} ({binsmall / MIB:.3f} MiB)')
    print(f'mov of an immediate in -16..15 other than 0: {movsmall} ({movsmall / MIB:.3f} MiB)')
    for op in br:
        print(f'{op}: {br[op]}, offset fits a signed byte for {brfit[op]} ({100 * brfit[op] / br[op]:.1f} %)')
    t = sum(brfit.values())
    print(f'branches with a one-byte offset: {t} ({t / MIB:.3f} MiB at one byte each)')


def cmd_half(insts):
    ld = st = 0
    ldb = 0
    for m in methods(insts):
        ins = [a for a in m if a[0] == 'I']
        for i, a in enumerate(ins):
            op = a[2]
            if op == 'LDRAW8':
                for j in range(i + 1, min(len(ins), i + 5)):
                    c = ins[j]
                    if c[2] == 'LDRAW8' and c[4] == a[4] and abs(int(c[5]) - int(a[5])) == 1:
                        if any(x[2] == 'SHL64ri' and x[5] == '8' for x in ins[j:j + 4]) and \
                           any(x[2] == 'OR64rr' for x in ins[j:j + 6]):
                            ld += 1
                            ldb += a[1] + c[1]
                            break
            elif op == 'STRAW8':
                for j in range(max(0, i - 5), i):
                    c = ins[j]
                    if c[2] == 'STRAW8' and c[4] == a[4] and abs(int(c[5]) - int(a[5])) == 1:
                        if any(x[2] in ('SRL64ri', 'SRL32ri') and x[5] == '8' for x in ins[max(0, j - 4):i + 1]):
                            st += 1
                            break
    print(f'halfword load sequences {ld} (15 bytes each now: two byte loads, shift, or), store sequences {st} (12 bytes: two byte stores and a shift)')
    print(f'a 4-byte 16-bit load and store would save about {(ld * 11 + st * 8) / MIB:.3f} MiB')


def main(argv):
    cmds = {'ops': (cmd_ops, 1), 'patterns': (cmd_patterns, 1), 'callrank': (cmd_callrank, 1),
            'globals': (cmd_globals, 2), 'outline': (cmd_outline, 2),
            'short': (cmd_short, 1), 'half': (cmd_half, 1)}
    if len(argv) < 2 or argv[1] not in cmds or len(argv) != 2 + cmds[argv[1]][1]:
        sys.exit(__doc__)
    cmds[argv[1]][0](*argv[2:])


if __name__ == '__main__':
    main(sys.argv)
