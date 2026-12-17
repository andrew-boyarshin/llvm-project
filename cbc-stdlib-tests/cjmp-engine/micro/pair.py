"""Pair the CBC instructions of each function of m.c (cbc.tsv from -cbc-print-instructions) with the AArch64
instructions of the same function (native.s from llvm-objdump) and print both with their sizes. Run by compare.sh."""
import re
cbc={};cur=None
for l in open('cbc.tsv'):
    t=l.rstrip('\n').split('\t')
    if t[0]=='F': cur=t[1]; cbc[cur]=[]
    elif t[0]=='I': cbc[cur].append((int(t[1]),' '.join(t[2:])))
nat={};cur=None
for l in open('native.s'):
    m=re.match(r'[0-9a-f]+ <(p\d\w+)>:',l)
    if m: cur=m.group(1); nat[cur]=[]; continue
    if re.match(r'[0-9a-f]+ <',l): cur=None; continue
    m=re.match(r'\s+[0-9a-f]+:\s+(R_\S+)\s+(.*)',l)
    if m: continue
    m=re.match(r'\s+[0-9a-f]+:\s+(\S+)\s*(.*)',l)
    if m and cur:
        a=re.sub(r'\s*<.*?>','',m.group(2)); nat[cur].append((m.group(1)+' '+a).strip())
for f in sorted(nat):
    c=cbc.get(f,[]); n=nat[f]
    print('--- %s   CBC %d bytes / native %d bytes'%(f,sum(x for x,_ in c),4*len(n)))
    for i in range(max(len(c),len(n))):
        L='%2d  %-38s'%c[i] if i<len(c) else ' '*42
        print('   %s | %s'%(L,n[i] if i<len(n) else ''))
