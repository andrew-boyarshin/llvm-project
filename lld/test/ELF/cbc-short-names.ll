; REQUIRES: x86
;; --cbc-short-names (agents/40 phase A) and --icf (agents/45 level 1) under --cbc. The deferred native link is not
;; available in the lit environment; the link map and the image are written before it.
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llvm-as a.ll -o a.bc

;; Without the options: real names, nothing folded, no tokens.
; RUN: ld.lld --cbc a.bc -shared --version-script=s.map -Map=m0 --cbc-emit=a0.cbc -o a0.so > log0 2>&1 || true
; RUN: FileCheck %s --check-prefix=PLAIN --implicit-check-not=" = ." < m0.cbc
; PLAIN: loc1

;; Short names: the local methods get tokens, the exported one and __cbc_lib_start keep their names.
; RUN: ld.lld --cbc a.bc -shared --version-script=s.map -Map=m1 --cbc-short-names --cbc-emit=a1.cbc -o a1.so > log1 2>&1 || true
; RUN: FileCheck %s --check-prefix=SHORT < m1.cbc
; SHORT: # short names
; SHORT-DAG: {{^ *[0-9]+}}  loc1 = .{{[0-9A-Za-z]{3}$}}
; SHORT-DAG: {{^ *[0-9]+}}  loc3 = .{{[0-9A-Za-z]{3}$}}
; SHORT-DAG: {{^ *[0-9]+}}  foo_a{{$}}
; SHORT-DAG: {{^ *[0-9]+}}  __cbc_lib_start{{$}}
;; The names of the local methods are no longer in the image; the exported one is.
; RUN: not grep -q loc1 a1.cbc
; RUN: grep -q foo_a a1.cbc
; RUN: grep -q loc1 a0.cbc

;; Identical code folding: loc1 and loc2 have the same body.
; RUN: ld.lld --cbc a.bc -shared --version-script=s.map -Map=m2 --icf=all --cbc-emit=a2.cbc -o a2.so > log2 2>&1 || true
; RUN: FileCheck %s --check-prefix=ICF < m2.cbc
; ICF: # icf: {{[1-9][0-9]*}} methods folded, {{[1-9][0-9]*}} bytes
; RUN: wc -c < a2.cbc > size2
; RUN: wc -c < a0.cbc > size0
; RUN: %python -c "import sys; a=int(open('size0').read()); b=int(open('size2').read()); sys.exit(0 if b < a else 1)"

;; A name that begins with '.' is refused when tokens are on (a fatal error of the writer).
; RUN: llvm-as dot.ll -o dot.bc
; RUN: not --crash ld.lld --cbc dot.bc -shared --cbc-short-names -o d.so 2>&1 | FileCheck %s --check-prefix=DOT
; DOT: begins with '.'

#--- s.map
{ global: foo_a; local: *; };
#--- a.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define internal i32 @loc1(i32 %x) noinline { %r = add i32 %x, 100
  ret i32 %r }
define internal i32 @loc2(i32 %x) noinline { %r = add i32 %x, 100
  ret i32 %r }
define internal i32 @loc3(i32 %x) noinline { %r = add i32 %x, 7
  ret i32 %r }
define i32 @foo_a(i32 %x) {
  %a = call i32 @loc1(i32 %x)
  %b = call i32 @loc2(i32 %a)
  %c = call i32 @loc3(i32 %b)
  ret i32 %c }
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
#--- dot.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define i32 @".odd"(i32 %x) { %r = add i32 %x, 1
  ret i32 %r }
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
