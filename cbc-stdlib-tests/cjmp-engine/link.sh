#!/usr/bin/env bash
# Link the CBC image of libkeels_android.so from $KEELS_WORK/cbc/obj (see agents/35-cjmp-engine-port.md).
# usage: KEELS_WORK=<dir> link.sh -L<dir with an empty libpthread.a> -Wl,--version-script=<libkeels_android.map> [more args]
# output: $KEELS_WORK/cbc/libkeels_cbc.so
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
S=${KEELS_WORK:-$HERE}
W=$S/cbc
P=${CBC_PREFIX:-$HERE/../../build-install-release}
NDK=${ANDROID_NDK_HOME:-/home/user/Android/Sdk/ndk/28.2.13676358}
TC=$NDK/toolchains/llvm/prebuilt/linux-x86_64
export KEELS_WORK=$S KEELS_LINKSET=${KEELS_LINKSET:-$HERE/linkset.json}
mkdir -p "$W"
python3 - <<'EOF'
import json, os
S=os.environ.get('KEELS_WORK', '.')
W=S+'/cbc'
ls=json.load(open(os.environ['KEELS_LINKSET']))
d=json.load(open(S+'/keels_compdb.json'))
byout={e['output']:i for i,e in enumerate(d)}
idx=list(ls['objs'])
for m in ls['miss']:
    if m in byout: idx.append(byout[m])
    else: print('no compdb entry for', m)
paths=[f'{W}/obj/{i}.o' for i in idx]
missing=[p for p in paths if not os.path.exists(p)]
print(len(paths),'inputs,',len(missing),'missing objects')
for p in missing[:20]: print('  missing',p)
open(W+"/link.rsp","w").write("\n".join([p for p in paths if os.path.exists(p)]+[W+"/obj/dead_stubs.o",W+"/obj/native_data.o"]))
EOF
cd "$W"
export CANGJIE_HOME=$S/cjhome
time "$P/bin/clang++" --target=aarch64-linux-android26 --sysroot="$TC/sysroot" -fcbc -shared -fPIC @link.rsp \
  -o libkeels_cbc.so -lm -ldl -llog -landroid -lEGL -lGLESv2 -lnativewindow "$@" > link.log 2>&1
echo "link rc=$?"
grep -c 'error:' link.log || true   # the count; grep exits 1 when it is 0
