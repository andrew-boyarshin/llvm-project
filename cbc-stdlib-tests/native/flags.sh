#!/usr/bin/env bash
# Linker options of a CBC link (agents/37): each named option does what it does in a native link.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
PREFIX="${PREFIX:-$ROOT/build-install-release}"
CC="$PREFIX/bin/clang"; NM="$PREFIX/bin/llvm-nm"; RE="$PREFIX/bin/llvm-readelf"; AR="$PREFIX/bin/llvm-ar"
if [[ -z "${CANGJIE_HOME:-}" ]]; then
  for f in "${ENVSETUP:-}" /home/user/dev/hotfix-sdk/cangjie/envsetup.sh; do
    [[ -n "$f" && -f "$f" ]] && source "$f" >/dev/null 2>&1 && break
  done
fi
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
cd "$work"
fail=0
ok()  { echo "PASS $1"; }
bad() { echo "FAIL $1"; shift; [[ $# -gt 0 ]] && cat "$@"; fail=1; }
dyn() { $NM -D --defined-only "$1" | awk '{print $3}'; }          # exported names
has() { dyn "$1" | grep -qx "$2"; }

# ---- --exclude-libs: bitcode archive and native archive -------------------------------------------------------------
cat > exa.c <<'EOT'
int exa_fn(int x) { return x + 1; }
EOT
cat > exn.c <<'EOT'
int exn_fn(int x) { return x + 2; }
EOT
cat > exmain.c <<'EOT'
extern int exa_fn(int), exn_fn(int);
int ex_main(int x) { return exa_fn(x) + exn_fn(x); }
EOT
$CC -fcbc -O1 -fPIC -fvisibility=default -c exa.c -o exa.o && rm -f libexa.a && $AR rc libexa.a exa.o
$CC -fno-cbc -O1 -fPIC -c exn.c -o exn.o && rm -f libexn.a && $AR rc libexn.a exn.o
$CC -fcbc -O1 -fPIC -fvisibility=default -shared exmain.c libexa.a libexn.a -o ex0.so > err 2>&1
if has ex0.so exa_fn && has ex0.so exn_fn; then ok exclude-libs-baseline; else bad exclude-libs-baseline err; fi
$CC -fcbc -O1 -fPIC -fvisibility=default -shared exmain.c libexa.a libexn.a -Wl,--exclude-libs,ALL -o ex1.so > err 2>&1
if has ex1.so ex_main && ! has ex1.so exa_fn && ! has ex1.so exn_fn; then ok exclude-libs-all; else bad exclude-libs-all err; fi
$CC -fcbc -O1 -fPIC -fvisibility=default -shared exmain.c libexa.a libexn.a -Wl,--exclude-libs,libexa.a -o ex2.so > err 2>&1
if has ex2.so exn_fn && ! has ex2.so exa_fn; then ok exclude-libs-named-bitcode; else bad exclude-libs-named-bitcode err; fi
$CC -fcbc -O1 -fPIC -fvisibility=default -shared exmain.c libexa.a libexn.a -Wl,--exclude-libs,libexn.a -o ex3.so > err 2>&1
if has ex3.so exa_fn && ! has ex3.so exn_fn; then ok exclude-libs-named-native; else bad exclude-libs-named-native err; fi

# ---- --dynamic-list / --export-dynamic: an executable exports what it is told to --------------------------------------
cat > dl.c <<'EOT'
#include <stdio.h>
__attribute__((visibility("default"))) int dl_pub(int x) { return x + 1; }
__attribute__((visibility("default"))) int dl_other(int x) { return x + 2; }
int main(void) { printf("%d\n", dl_pub(1) + dl_other(1)); return 0; }
EOT
echo '{ dl_pub; };' > dl.list
$CC -fcbc -O1 dl.c -o dl_plain > err 2>&1
if [[ "$(./dl_plain)" == 5 ]] && has dl_plain __cbc_host && ! has dl_plain dl_pub && ! has dl_plain dl_other; then ok exe-exports-only-what-it-needs; else bad exe-exports-only-what-it-needs err; fi
$CC -fcbc -O1 dl.c -Wl,--dynamic-list=dl.list -o dl_list > err 2>&1
if [[ "$(./dl_list)" == 5 ]] && has dl_list dl_pub && ! has dl_list dl_other; then ok exe-dynamic-list; else bad exe-dynamic-list err; fi
$CC -fcbc -O1 dl.c -Wl,--export-dynamic-symbol=dl_other -o dl_sym > err 2>&1
if has dl_sym dl_other && ! has dl_sym dl_pub; then ok exe-export-dynamic-symbol; else bad exe-export-dynamic-symbol err; fi
$CC -fcbc -O1 dl.c -rdynamic -o dl_rdyn > err 2>&1
if [[ "$(./dl_rdyn)" == 5 ]] && has dl_rdyn dl_pub && has dl_rdyn dl_other; then ok exe-rdynamic; else bad exe-rdynamic err; fi
$CC -fcbc -O1 dl.c -Wl,--export-dynamic -o dl_ed > err 2>&1
if has dl_ed dl_pub && has dl_ed dl_other; then ok exe-export-dynamic; else bad exe-export-dynamic err; fi
# a listed symbol that a version script makes local stays hidden
echo '{ global: dl_other; local: *; };' > dl.map
$CC -fcbc -O1 dl.c -Wl,--dynamic-list=dl.list -Wl,--version-script=dl.map -o dl_vs > err 2>&1
if ! has dl_vs dl_pub; then ok dynamic-list-version-script-wins; else bad dynamic-list-version-script-wins err; fi
# -Bsymbolic with a listed CBC definition: warned
$CC -fcbc -O1 -fvisibility=default -shared -fPIC dl.c -Wl,-Bsymbolic -Wl,--dynamic-list=dl.list -o dl_bs.so > err 2>&1
if grep -q "listed in --dynamic-list but a CBC definition is always bound symbolically" err; then ok bsymbolic-dynamic-list-warning; else bad bsymbolic-dynamic-list-warning err; fi

# ---- -Bsymbolic: a table entry for a default-visibility native symbol is not preemptible -------------------------------
cat > bsn.c <<'EOT'
int bs_nat(int x) { return x + 1; }
EOT
cat > bsm.c <<'EOT'
extern int bs_nat(int);
int bs_use(int x) { return bs_nat(x); }
EOT
$CC -fno-cbc -O1 -fPIC -c bsn.c -o bsn.o
$CC -fcbc -O1 -fPIC -fvisibility=default -shared bsm.c bsn.o -o bs0.so > err 2>&1
$CC -fcbc -O1 -fPIC -fvisibility=default -shared bsm.c bsn.o -Wl,-Bsymbolic -o bs1.so > err2 2>&1
if $RE -r bs0.so | grep -q "bs_nat" && ! $RE -r bs1.so | grep -q "bs_nat"; then ok bsymbolic-table-entry; else bad bsymbolic-table-entry err err2; fi

# ---- -soname chain: a library's soname is what its consumers record -----------------------------------------------------
cat > sa.c <<'EOT'
int sa_fn(int x) { return x + 1; }
EOT
cat > sb.c <<'EOT'
extern int sa_fn(int);
int sb_fn(int x) { return sa_fn(x); }
EOT
$CC -fcbc -O1 -fPIC -fvisibility=default -shared sa.c -Wl,-soname,libsa_t.so.7 -o libsa.so > err 2>&1
$CC -fcbc -O1 -fPIC -fvisibility=default -shared sb.c ./libsa.so -o libsb.so > err2 2>&1
if $RE -d libsb.so | grep NEEDED | grep -q "libsa_t.so.7"; then ok soname-chain; else bad soname-chain err err2; fi
$CC -fcbc -O1 sa.c -Wl,-soname,x -o sa_exe -Dmain=main 2>&1 | grep -q "has no meaning for an executable" || true

# ---- dependent libraries -----------------------------------------------------------------------------------------------
cat > dep.c <<'EOT'
#pragma comment(lib, "z")
extern unsigned long crc32(unsigned long, const unsigned char *, unsigned);
unsigned long dep_f(const unsigned char *p) { return crc32(0, p, 3); }
EOT
$CC -fcbc -O1 -fPIC -shared dep.c -o dep1.so > err 2>&1
$CC -fcbc -O1 -fPIC -shared dep.c -Wl,--no-dependent-libraries -o dep2.so > err2 2>&1
if $RE -d dep1.so | grep NEEDED | grep -q libz && ! $RE -d dep2.so | grep NEEDED | grep -q libz; then ok dependent-libraries; else bad dependent-libraries err err2; fi

# ---- -u pulls an archive member for the native part; a symbol the image defines is not forwarded ------------------------
cat > unat.c <<'EOT'
int u_unused(int x) { return x + 9; }
EOT
cat > ump.c <<'EOT'
int u_main(int x) { return x; }
EOT
$CC -fno-cbc -O1 -fPIC -c unat.c -o unat.o && rm -f libunat.a && $AR rc libunat.a unat.o
$CC -fcbc -O1 -fPIC -fvisibility=default -shared ump.c libunat.a -o u0.so > err 2>&1
$CC -fcbc -O1 -fPIC -fvisibility=default -shared ump.c libunat.a -Wl,-u,u_unused -o u1.so > err2 2>&1
if ! has u0.so u_unused && has u1.so u_unused; then ok undefined-pulls-native-member; else bad undefined-pulls-native-member err err2; fi
$CC -fcbc -O1 -fPIC -fvisibility=default -shared ump.c -Wl,-u,u_main -o u2.so > err 2>&1
if [[ -f u2.so ]] && ! grep -q "undefined symbol" err; then ok undefined-of-cbc-definition; else bad undefined-of-cbc-definition err; fi

# ---- --wrap (image and native part), compared with the native result ------------------------------------------------------
cat > wa.c <<'EOT'
#include <stdio.h>
extern int foo(void);
int main(void) { printf("%d\n", foo()); return 0; }
EOT
cat > wb.c <<'EOT'
int foo(void) { return 1; }
extern int __real_foo(void);
int __wrap_foo(void) { return __real_foo() + 40; }
EOT
$CC -fno-cbc -O1 -fno-inline wa.c wb.c -Wl,--wrap=foo -o wrap_nat > err 2>&1
$CC -fcbc -O1 -fno-inline wa.c wb.c -Wl,--wrap=foo -o wrap_cbc > err2 2>&1
$CC -fcbc -O1 -fno-inline wa.c wb.c -o wrap_none > err3 2>&1
if [[ "$(./wrap_nat)" == 41 && "$(./wrap_cbc)" == 41 && "$(./wrap_none)" == 1 ]]; then ok wrap-image; else bad wrap-image err err2 err3; fi
cat > wn.c <<'EOT'
extern int foo(void);
int wn_call(void) { return foo(); }
EOT
cat > wm.c <<'EOT'
#include <stdio.h>
extern int wn_call(void);
int main(void) { printf("%d\n", wn_call()); return 0; }
EOT
cat > wf.c <<'EOT'
int foo(void) { return 1; }
extern int __real_foo(void);
int __wrap_foo(void) { return __real_foo() + 40; }
EOT
$CC -fno-cbc -O1 -fPIC -fno-inline -c wn.c -o wn.o
$CC -fno-cbc -O1 -fno-inline wm.c wn.o wf.c -Wl,--wrap=foo -o wrapn_nat > err 2>&1
$CC -fcbc -O1 -fno-inline wm.c wn.o wf.c -Wl,--wrap=foo -o wrapn_cbc > err2 2>&1
if [[ "$(./wrapn_nat)" == 41 && "$(./wrapn_cbc)" == 41 ]]; then ok wrap-native-input; else bad wrap-native-input err err2; fi

# ---- --wrap of a data symbol -----------------------------------------------------------------------------------------------
cat > wda.c <<'EOT'
#include <stdio.h>
extern int wv;
extern int real_wv(void);
int main(void) { printf("%d %d\n", wv, real_wv()); return 0; }
EOT
cat > wdb.c <<'EOT'
int wv = 1;
int __wrap_wv = 100;
extern int __real_wv;
int real_wv(void) { return __real_wv; }
EOT
$CC -fno-cbc -O1 wda.c wdb.c -Wl,--wrap=wv -o wd_nat > err 2>&1
$CC -fcbc -O1 wda.c wdb.c -Wl,--wrap=wv -o wd_cbc > err2 2>&1
if [[ "$(./wd_nat)" == "100 1" && "$(./wd_cbc)" == "100 1" ]]; then ok wrap-data-symbol; else bad wrap-data-symbol err err2; fi

# ---- --no-undefined / -z defs checked in the CBC link ---------------------------------------------------------------------------
cat > un.c <<'EOT'
#include <stdio.h>
#include <math.h>
extern int no_such_function(int);
int un_use(int x) { printf("%f\n", sin(x)); return no_such_function(x); }
EOT
cat > unz.c <<'EOT'
#include <stdio.h>
#include <math.h>
extern unsigned long crc32(unsigned long, const unsigned char *, unsigned);
int unz_use(int x) { printf("%f %lu\n", sin(x), crc32(0, (const unsigned char *)"ab", 2)); return x; }
EOT
$CC -fcbc -O1 -fPIC -shared un.c -o un0.so > err 2>&1; rc0=$?
$CC -fcbc -O1 -fPIC -shared un.c -Wl,--no-undefined -o un1.so > err1 2>&1; rc1=$?
$CC -fcbc -O1 -fPIC -shared un.c -Wl,-z,defs -o un2.so > err2 2>&1; rc2=$?
if [[ $rc0 -eq 0 && $rc1 -ne 0 && $rc2 -ne 0 ]] && grep -q "undefined symbol: no_such_function" err1 err2; then ok no-undefined-cbc-symbol; else bad no-undefined-cbc-symbol err1 err2; fi
$CC -fcbc -O1 -fPIC -shared un.c -Wl,--no-undefined -Wl,--warn-unresolved-symbols -o un3.so > err 2>&1; rc3=$?
$CC -fcbc -O1 -fPIC -shared un.c -Wl,--no-undefined -Wl,--unresolved-symbols=ignore-all -o un4.so > err2 2>&1; rc4=$?
if [[ $rc3 -eq 0 && $rc4 -eq 0 ]] && grep -q "warning: CBC: undefined symbol" err && ! grep -q "undefined symbol" err2; then ok no-undefined-policies; else bad no-undefined-policies err err2; fi
$CC -fcbc -O1 -fPIC -shared unz.c -Wl,--no-undefined -o un5.so > err 2>&1; rc5=$?
$CC -fcbc -O1 -fPIC -shared unz.c -lz -Wl,--no-undefined -o un6.so > err2 2>&1; rc6=$?
if [[ $rc5 -ne 0 && $rc6 -eq 0 ]] && grep -q "undefined symbol: crc32" err; then ok no-undefined-libraries-of-the-link; else bad no-undefined-libraries-of-the-link err err2; fi

# ---- -Map: the native link's map, and one of the CBC image -----------------------------------------------------------------------
$CC -fcbc -O1 -fPIC -fvisibility=default -shared exmain.c libexa.a libexn.a -Wl,-Map=ex.map -o exm.so > err 2>&1
if [[ -s ex.map && -s ex.map.cbc ]] && grep -q "^# CBC image of exm.so" ex.map.cbc && grep -q " exa_fn" ex.map.cbc && grep -q "native table: " ex.map.cbc; then ok map-of-the-cbc-image; else bad map-of-the-cbc-image err; fi

# ---- clang: -pie is accepted for an executable, -no-pie is refused ------------------------------------------------------------------
$CC -fcbc -O1 dl.c -pie -o pie_exe > err 2>&1; rc1=$?
$CC -fcbc -O1 dl.c -no-pie -o nopie_exe > err2 2>&1; rc2=$?
if [[ $rc1 -eq 0 && "$(./pie_exe)" == 5 ]] && ! grep -q "unused" err && [[ $rc2 -ne 0 ]] && grep -q "unsupported option '-no-pie'" err2; then ok clang-pie-and-no-pie; else bad clang-pie-and-no-pie err err2; fi

# ---- --defsym of a CBC symbol is refused ------------------------------------------------------------------------------------
$CC -fcbc -O1 -fPIC -fvisibility=default -shared exmain.c libexa.a -Wl,--defsym=ex_alias=exa_fn -o ds.so > err 2>&1
if [[ $? -ne 0 ]] && ! [[ -f ds.so ]] && grep -q "defined by CBC code" err; then ok defsym-cbc-symbol-refused; else bad defsym-cbc-symbol-refused err; fi

# ---- the clang driver: -z, -s, -rdynamic are forwarded; -static and -fuse-ld=bfd are errors ------------------------------------
$CC -fcbc -O1 -fPIC -fvisibility=default -shared sa.c -z now -s -o cd.so > err 2>&1
if $RE -d cd.so | grep -qi 'BIND_NOW\|FLAGS.*NOW' && ! $RE -S cd.so | grep -q ' \.symtab' && ! grep -q "unused" err; then ok clang-z-and-s; else bad clang-z-and-s err; fi
$CC -fcbc -O1 -fPIC -shared sa.c -static -o cs.so > err 2>&1; rc1=$?
$CC -fcbc -O1 -fPIC -shared sa.c -fuse-ld=bfd -o cb.so > err2 2>&1; rc2=$?
if [[ $rc1 -ne 0 && $rc2 -ne 0 ]] && grep -q "unsupported option" err && grep -q "unsupported option" err2; then ok clang-static-and-fuse-ld-errors; else bad clang-static-and-fuse-ld-errors err err2; fi

# ---- diagnostics of the verdict table ----------------------------------------------------------------------------------------
$CC -fcbc -O1 -fPIC -shared sa.c -Wl,--emit-relocs -o w1.so > err 2>&1
if grep -q "emit-relocs is not supported" err; then ok unsupported-option-warns; else bad unsupported-option-warns err; fi
$CC -fcbc -O1 -fPIC -shared sa.c -Wl,-soname,libq.so -Wl,-Bsymbolic -Wl,--exclude-libs,ALL -Wl,--dynamic-list=dl.list -Wl,-z,now -o w2.so > err 2>&1
if ! grep -q "is ignored\|is not supported" err; then ok no-spurious-warnings; else bad no-spurious-warnings err; fi
$CC -fcbc -O1 -fPIC -shared sa.c -Wl,--fatal-warnings -Wl,--emit-relocs -o w3.so > err 2>&1
if [[ $? -ne 0 ]]; then ok fatal-warnings-makes-unsupported-an-error; else bad fatal-warnings-makes-unsupported-an-error err; fi
exit $fail
