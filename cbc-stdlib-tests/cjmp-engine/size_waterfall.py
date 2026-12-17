"""Byte-exact comparison of a stripped CBC library with the stripped native library, category by category
(agents/39-cjmp-engine-size.md, section 3). Every byte of both files is in one row; the rows add up to the file sizes.
usage: python3 -I size_waterfall.py cbc.stripped.so cbc.map.cbc native.stripped.so
  cbc.map.cbc is written next to the -Map file of the link; the native library must have .gnu_debugdata removed.
Environment: CBC_ENGINE (checkout of cbc-engine, default ~/dev/cbc-engine), LLVM_BIN (default ../../build-install-release/bin)."""
import sys, os, re, subprocess, collections as C
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
os.environ.setdefault('CBC_ENGINE', os.path.expanduser('~/dev/cbc-engine'))
import size_review as R
B = os.environ.get('LLVM_BIN', os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'build-install-release', 'bin')) + '/'
M = 2**20
def sections(path):
    out = {}
    for l in subprocess.check_output([B + 'llvm-readelf', '-SW', path], text=True).splitlines():
        m = re.match(r'\s+\[\s*(\d+)\]\s+(\.\S+)\s+(\S+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)', l)
        if m and m.group(3) != 'NOBITS': out[m.group(2)] = int(m.group(6), 16)
    return out
cbc_path, mapf, nat_path = sys.argv[1:4]
cs, w, img = R.walk(cbc_path)
lab = C.Counter()
strs = []
for sp in w.rmap.spans:
    p_ = cs._summary_path(sp.label)
    lab[' / '.join(p_)] += sp.end - sp.start
    if p_[0] == 'strings': strs.append(sp.end - sp.start)
strs.sort(reverse=True)
init = 0
for l in open(mapf):
    t = l.split()
    if len(t) >= 2 and t[0].isdigit() and t[1].startswith('__cbc_image_init'): init += int(t[0])
hdr = open(mapf).read(400)
image_size = int(re.search(r'image file: (\d+)', hdr).group(1))
relocs_tab = strs[1]
def L(prefix): return sum(v for k, v in lab.items() if k == prefix or k.startswith(prefix + ' /'))
if os.environ.get('LABELS'):
    for k, v in lab.most_common(): print('   label %-50s %9d' % (k, v))
s = sections(cbc_path); n = sections(nat_path)
ctot = os.path.getsize(cbc_path); ntot = os.path.getsize(nat_path) - n.pop('.gnu_debugdata', 0)
def take(d, *names): return sum(d.get(x, 0) for x in names)
code_total = L('method code')
instr = lab.get('method code / instructions', 0) or L('method code/instructions')
rows = []
def row(name, c, nv): rows.append((name, c, nv))
DYN = ('.dynsym', '.dynstr', '.hash', '.gnu.hash', '.gnu.version', '.gnu.version_r', '.dynamic')
blobs = lab['strings: binary blobs'] if 'strings: binary blobs' in lab else None
ex = lab.get('method code / exceptions', 0); gc = lab.get('method code / gc maps', 0); sm = lab.get('method code / stack maps', 0); pro = lab.get('method code / prologue', 0)
strings = L('strings'); defs = L('method definitions'); types = L('type definitions')
pool_names = 0
for l in open(mapf): pass
json_like = dict(instr=instr, ex=ex, gc=gc, sm=sm, pro=pro, strings=strings, defs=defs, types=types)
image_other = image_size - (instr + ex + gc + sm + pro + strings + defs + types)
names_text = strings - strs[0] - strs[1]
data_image = strings - names_text - relocs_tab
rodata_outside = s['.rodata'] - image_size
row('instructions of functions', instr - init, take(n, '.text', '.plt'))
row('load-time pointer fixups: __cbc_image_init code | .rela.*', init, take(n, '.rela.dyn', '.rela.plt'))
row('load-time pointer fixups: image-relative offset table', relocs_tab, 0)
row('data', data_image + rodata_outside + take(s, '.data.rel.ro', '.data', '.got', '.got.plt', '.init_array'), take(n, '.rodata', '.data.rel.ro', '.data', '.got', '.got.plt', '.init_array'))
row('unwinding and exception tables', ex + take(s, '.eh_frame', '.eh_frame_hdr', '.gcc_except_table'), take(n, '.eh_frame', '.eh_frame_hdr', '.gcc_except_table'))
row('dynamic symbol tables', take(s, *DYN), take(n, *DYN))
row('method definitions', defs, 0)
row('method name lookup table', types, 0)
row('method name text', names_text, 0)
row('code object headers', pro, 0)
row('GC maps and stack maps', gc + sm, 0)
row('native-to-CBC entry stubs (.cbc.tramp)', s.get('.cbc.tramp', 0), 0)
row('native glue code linked in (.text + .plt)', take(s, '.text', '.plt'), 0)
cs_ = sum(r[1] for r in rows); ns_ = sum(r[2] for r in rows)
row('headers, relocations of the glue, padding', ctot - cs_, ntot - ns_)
print('%-58s %8s %8s %8s' % ('MiB', 'CBC', 'native', 'gap'))
for name, c, nv in rows: print('%-58s %8.3f %8.3f %+8.3f' % (name, c / M, nv / M, (c - nv) / M))
print('%-58s %8.3f %8.3f %+8.3f' % ('TOTAL', ctot / M, ntot / M, (ctot - ntot) / M))
