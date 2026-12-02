#!/usr/bin/env python3
"""See agents/35-cjmp-engine-port.md.
Compile every Android arm64 TU of the CJMP-Engine (keels) GN build with the CBC toolchain (agents/33 features).
C/C++ -> CBC bitcode (clang -fcbc, native fallback on), .S -> native object (assembler is not affected by -fcbc).
usage: run.py JOBS [only-failed-from res.json]"""
import json, shlex, subprocess, sys, os, concurrent.futures as cf, time, re

HERE = os.path.dirname(os.path.abspath(__file__))
S = os.environ.get('KEELS_WORK', HERE)      # holds keels_compdb.json (ninja -t compdb in out/keels)
W = S + '/cbc'                               # objects: $W/obj/<compdb index>.o
P = os.environ.get('CBC_PREFIX', os.path.abspath(HERE + '/../../build-install-release'))
NDK = os.environ.get('ANDROID_NDK_HOME', '/home/user/Android/Sdk/ndk/28.2.13676358')
TC = NDK + '/toolchains/llvm/prebuilt/linux-x86_64'
EXTRA = os.environ.get('KEELS_EXTRA', '').split()   # extra flags for experiments
d = json.load(open(S + '/keels_compdb.json'))

DROP1 = {'-MMD', '-fcolor-diagnostics', '-nostdinc++', '-fdebug-info-for-profiling', '-g1', '-Wthread-safety',
         '-flto=thin', '-femulated-tls'}   # emulated TLS is the CBC default
DROP2 = {'-MF', '-mllvm', '-o'}
# source-level portability fixes only; no SIMD/ASM workarounds any more
# (-DSKNX_NO_SIMD, ... are gone: NEON is a native fallback now)
DROPDEF = {'-DSKVM_JIT_WHEN_POSSIBLE'}   # SkVM JIT emits native code at run time, see report
CXX_PRE = ['-include', 'atomic', '-include', 'mutex', '-include', 'string', '-include', 'fstream', '-include', 'iterator',
           '-include', 'cstdlib', '-include', 'algorithm', '-include', 'vector', '-include', 'memory', '-include',
           'functional', '-include', 'new', '-include', 'cmath', '-include', 'locale']

rows = []
for i, e in enumerate(d):
    t = shlex.split(e['command'])
    if not any(x.startswith('--target=aarch64-linux-android') for x in t):
        continue
    ext = e['file'].rsplit('.', 1)[-1]
    if ext not in ('c', 'cc', 'cpp', 'S'):
        continue
    k = 1 if t[0].endswith('ccache') else 0
    cxx = t[k].endswith('clang++')
    t = t[k + 1:]
    out = []; j = 0
    while j < len(t):
        x = t[j]
        if x in DROP2: j += 2; continue
        if x == '-Xclang' and t[j + 1] in ('-mllvm', '-instcombine-lower-dbg-declare=0'): j += 2; continue
        if x in DROP1 or x in DROPDEF or x.startswith(('--target=', '--sysroot=', '-stdlib=', '-fprofile', '-fcoverage')):
            j += 1; continue
        if x == '-isystem' and 'c++/v1' in t[j + 1]: j += 2; continue
        if x.startswith('-isystem') and 'c++/v1' in x: j += 1; continue
        out.append(x); j += 1
    o = f'{W}/obj/{i}.o'
    srcf = e['file']
    if ext == 'S':
        # CBC reaches native symbols with dlsym, so they must not be hidden (perlasm emits `.hidden`); .protected keeps them exported
        # but non-preemptible, so asm-to-asm branches stay direct (conditional branches cannot reach a PLT entry)
        os.makedirs(W + '/asm', exist_ok=True)
        base = os.path.join(e['directory'], e['file'])
        txt = open(base).read()
        import re as _re
        txt = _re.sub(r'(?m)^([ \t]*)\.hidden\b', r'\1.protected', txt)
        mod = f'{W}/asm/{i}.S'
        open(mod, 'w').write(txt)
        out = [mod if x == e['file'] else x for x in out]
    if ext == 'S':
        cmd = [P + '/bin/clang', '--target=aarch64-linux-android'+os.environ.get('API','26')+'', '--sysroot=' + TC + '/sysroot', '-w'] + out + ['-o', o]
    else:
        cmd = [P + '/bin/' + ('clang++' if cxx else 'clang'), '--target=aarch64-linux-android'+os.environ.get('API','26')+'',
               '--sysroot=' + TC + '/sysroot', '-fcbc', '-fvisibility=default', '-w', '-Rpass=cbc-native-fallback'] + EXTRA + out + ['-o', o]
        if cxx: cmd[1:1] = CXX_PRE
        # data that native assembly refers to must be native-owned (agents/30 R7): the whole TU is native code
        if e['file'].endswith('openssl/crypto/armcap.c'):
            # the data the OpenSSL assembly reads lives in a plain native object (native_data.c); armcap.c only declares it
            os.makedirs(W + '/patched', exist_ok=True)
            src = os.path.join(e['directory'], e['file'])
            txt = open(src).read()
            for v in ('OPENSSL_armcap_P', 'OPENSSL_arm_midr', 'OPENSSL_armv8_rsa_neonized'):
                txt = txt.replace(f'unsigned int {v} = 0;', f'extern unsigned int {v};')
            pf = W + '/patched/armcap.c'
            open(pf, 'w').write(txt)
            cmd = [pf if x == e['file'] else x for x in cmd]
            cmd[1:1] = ['-fcbc-default-mode=native', '-I' + os.path.dirname(src)]
        
    rows.append(dict(i=i, file=e['file'], dir=e['directory'], cmd=cmd))

only = None
if len(sys.argv) > 2:
    only = {x['i'] for x in json.load(open(sys.argv[2])) if x['rc'] != 0}
    rows = [r for r in rows if r['i'] in only]
os.makedirs(W + '/obj', exist_ok=True)
print(len(rows), flush=True)
REM = re.compile(r"remark: '([^']+)' compiled as native code: (.*?) \[-Rpass")

def run(r):
    t0 = time.time()
    try:
        p = subprocess.run(r['cmd'], cwd=r['dir'], capture_output=True, text=True, timeout=900)
        return r, p.returncode, p.stderr, time.time() - t0
    except subprocess.TimeoutExpired:
        return r, -9, 'timeout', 900

res = []
with cf.ThreadPoolExecutor(int(sys.argv[1]) if len(sys.argv) > 1 else 16) as ex:
    for n, (r, rc, err, dt) in enumerate(ex.map(run, rows)):
        nat = REM.findall(err)
        errs = '\n'.join(l for l in err.splitlines() if ' error:' in l or 'LLVM ERROR' in l or 'Stack dump' in l)[:3000]
        res.append(dict(i=r['i'], file=r['file'], rc=rc, err=errs, dt=dt, native=nat))
        if n % 250 == 0: print(n, sum(1 for x in res if x['rc'] == 0), flush=True)
out = W + ('/res.json' if only is None else '/res_retry.json')
json.dump(res, open(out, 'w'))
print('ok', sum(1 for x in res if x['rc'] == 0), 'of', len(res))
