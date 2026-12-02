#!/usr/bin/env bash
# Linker options (agents/37): link the same native-only source natively (-fno-cbc) and as a CBC product with the same
# flags and compare ELF facts: SONAME, RUNPATH, BIND_NOW, build-id, .symtab, RELRO, stack flags, hash style, .comment-free
# strip. Expected differences (DT_NEEDED: the engine, libm) are not part of the facts.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
PREFIX="${PREFIX:-$ROOT/build-install-release}"
CC="$PREFIX/bin/clang"; RE="$PREFIX/bin/llvm-readelf"
if [[ -z "${CANGJIE_HOME:-}" ]]; then
  for f in "${ENVSETUP:-}" /home/user/dev/hotfix-sdk/cangjie/envsetup.sh; do
    [[ -n "$f" && -f "$f" ]] && source "$f" >/dev/null 2>&1 && break
  done
fi
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
cd "$work"
cat > lib.c <<'EOT'
int pub(int x) { return x + 1; }
EOT
facts() {
  local f=$1 d p
  d=$($RE -d "$f"); p=$($RE -lW "$f")
  echo "SONAME=$(echo "$d" | grep -c SONAME)"
  echo "RUNPATH=$(echo "$d" | grep -ci 'RUNPATH\|RPATH')"
  echo "NOW=$(echo "$d" | grep -ci 'BIND_NOW\|FLAGS.*NOW')"
  echo "BUILDID=$($RE -n "$f" | grep -c 'Build ID')"
  echo "SYMTAB=$($RE -S "$f" | grep -c ' \.symtab')"
  echo "RELRO=$(echo "$p" | grep -c GNU_RELRO)"
  echo "STACK=$(echo "$p" | grep GNU_STACK | awk '{print $(NF-1)}')"
  echo "GNUHASH=$(echo "$d" | grep -c GNU_HASH)"
}
fail=0
row() { # name, flags...
  local n=$1; shift
  $CC -fno-cbc -O1 -fPIC -shared lib.c "$@" -o n_$n.so > n_$n.err 2>&1; local nrc=$?
  $CC -fcbc    -O1 -fPIC -fvisibility=default -shared lib.c "$@" -o c_$n.so > c_$n.err 2>&1; local crc=$?
  if [[ $nrc -ne 0 || $crc -ne 0 ]]; then echo "FAIL flags-diff-$n (native rc=$nrc, cbc rc=$crc)"; cat n_$n.err c_$n.err; fail=1; return; fi
  facts n_$n.so > n_$n.f; facts c_$n.so > c_$n.f
  if diff -u n_$n.f c_$n.f > d_$n.txt; then echo "PASS flags-diff-$n"; else echo "FAIL flags-diff-$n (< native, > cbc)"; cat d_$n.txt; fail=1; fi
}
row base
row soname -Wl,-soname,libfoo.so.1
row rpath -Wl,-rpath,/opt/x
row buildid -Wl,--build-id
row znow -Wl,-z,now
row znorelro -Wl,-z,norelro
row zexecstack -Wl,-z,execstack
row zstack -Wl,-z,noexecstack
row hashsysv -Wl,--hash-style=sysv
row strip -Wl,-s
row stripall -Wl,--strip-all
row clang_znow -Wl,-z,relro,-z,now
exit $fail
