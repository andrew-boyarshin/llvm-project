#!/usr/bin/env bash
# --version-script differential (agents/36 D1): the same sources and script are linked natively (-fno-cbc) and as
# a CBC image; both must export the same symbols.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
PREFIX="${PREFIX:-$ROOT/build-install-release}"
CXX="$PREFIX/bin/clang++"
NM="$PREFIX/bin/llvm-nm"
if [[ -z "${CANGJIE_HOME:-}" ]]; then
  for f in "${ENVSETUP:-}" /home/user/dev/hotfix-sdk/cangjie/envsetup.sh; do
    [[ -n "$f" && -f "$f" ]] && source "$f" >/dev/null 2>&1 && break
  done
fi
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
cd "$work"
fail=0
script() { cat > "$1.map"; }
script exact_beats_wild   <<'M'
{ global: foo*; local: foobar; *; };
M
script local_only         <<'M'
{ local: bar; };
M
script named_nodes        <<'M'
V1 { global: foo_a; local: *; };
V2 { global: baz_*; } V1;
M
script local_wildcards    <<'M'
{ global: foo_?; local: foo*; bar; };
M
script local_star_last    <<'M'
V1 { global: foo_a; };
V2 { global: baz_*; local: *; } V1;
M
script star_global_named  <<'M'
V1 { global: foo_*; local: *; };
M
script cpp_exact          <<'M'
{ global: extern "C++" { "ns::f(int)"; }; foo_a; local: *; };
M
script cpp_wildcard       <<'M'
{ global: extern "C++" { ns::*; }; local: *; };
M
script cpp_local          <<'M'
{ local: extern "C++" { "ns::f(char)"; }; };
M
script empty              <<'M'
{ };
M
for s in exact_beats_wild local_only named_nodes local_wildcards local_star_last star_global_named cpp_exact cpp_wildcard cpp_local empty; do
  flags=(-O1 -fvisibility=default -shared -fPIC -Wl,--version-script=$s.map "$HERE/vs_diff.cpp")
  $CXX -fno-cbc "${flags[@]}" -o n_$s.so > n_$s.err 2>&1; nrc=$?
  $CXX -fcbc    "${flags[@]}" -o c_$s.so > c_$s.err 2>&1; crc=$?
  if [[ $nrc -ne 0 || $crc -ne 0 ]]; then echo "FAIL vs-diff-$s (native rc=$nrc, cbc rc=$crc)"; cat n_$s.err c_$s.err; fail=1; continue; fi
  for k in n c; do
    $NM -D --defined-only ${k}_$s.so | awk '{print $3}' | sed 's/@.*//' | grep -E '^(foo|bar|baz|_ZN2ns)' | sort > $k.$s.txt
  done
  if diff -u n.$s.txt c.$s.txt > d.$s.txt; then echo "PASS vs-diff-$s"; else echo "FAIL vs-diff-$s (< native, > cbc)"; cat d.$s.txt; fail=1; fi
done
exit $fail
