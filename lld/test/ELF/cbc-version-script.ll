; REQUIRES: x86
;; --version-script under --cbc: a definition is exported exactly when a native lld link would export it
;; (agents/36 D1). Exact patterns beat wildcards, `local:` patterns count, named version nodes count.
;; The deferred native link is not available in the lit environment; the list of exports is printed before it.
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llvm-as a.ll -o a.bc

;; exact `local: foobar` beats the wildcard `global: foo*`.
; RUN: ld.lld --cbc a.bc -shared --version-script=s1.map --cbc-print-exports -o s1.so > s1.log 2>&1 || true
; RUN: FileCheck %s --check-prefix=S1 --implicit-check-not=cbc-export: < s1.log
; S1-DAG: cbc-export: __cbc_lib_start default
; S1-DAG: cbc-export: foo_a default
; S1-DAG: cbc-export: foo_b default

;; `local: bar;` without `local: *` hides only bar.
; RUN: ld.lld --cbc a.bc -shared --version-script=s2.map --cbc-print-exports -o s2.so > s2.log 2>&1 || true
; RUN: FileCheck %s --check-prefix=S2 --implicit-check-not=cbc-export: < s2.log
; S2-DAG: cbc-export: __cbc_lib_start default
; S2-DAG: cbc-export: foo_a default
; S2-DAG: cbc-export: foo_b default
; S2-DAG: cbc-export: foobar default
; S2-DAG: cbc-export: baz_x default
; S2-DAG: cbc-export: baz_y default

;; `local: *` in a named node.
; RUN: ld.lld --cbc a.bc -shared --version-script=s3.map --cbc-print-exports -o s3.so > s3.log 2>&1 || true
; RUN: FileCheck %s --check-prefix=S3 --implicit-check-not=cbc-export: < s3.log
; S3-DAG: cbc-export: __cbc_lib_start default
; S3-DAG: cbc-export: foo_a default
; S3-DAG: cbc-export: baz_x default
; S3-DAG: cbc-export: baz_y default

;; `local:` wildcards.
; RUN: ld.lld --cbc a.bc -shared --version-script=s4.map --cbc-print-exports -o s4.so > s4.log 2>&1 || true
; RUN: FileCheck %s --check-prefix=S4 --implicit-check-not=cbc-export: < s4.log
; S4-DAG: cbc-export: __cbc_lib_start default
; S4-DAG: cbc-export: foo_a default
; S4-DAG: cbc-export: foo_b default
; S4-DAG: cbc-export: baz_x default
; S4-DAG: cbc-export: baz_y default

;; No script: everything with default visibility is exported.
; RUN: ld.lld --cbc a.bc -shared --cbc-print-exports -o s0.so > s0.log 2>&1 || true
; RUN: FileCheck %s --check-prefix=S0 --implicit-check-not=cbc-export: < s0.log
; S0-DAG: cbc-export: __cbc_lib_start default
; S0-DAG: cbc-export: foo_a default
; S0-DAG: cbc-export: foo_b default
; S0-DAG: cbc-export: foobar default
; S0-DAG: cbc-export: bar default
; S0-DAG: cbc-export: baz_x default
; S0-DAG: cbc-export: baz_y default

#--- s1.map
{ global: foo*; local: foobar; *; };
#--- s2.map
{ local: bar; };
#--- s3.map
V1 { global: foo_a; local: *; };
V2 { global: baz_*; } V1;
#--- s4.map
{ global: foo_?; local: foo*; bar; };
#--- a.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define i32 @foo_a(i32 %x) { %r = add i32 %x, 1
  ret i32 %r }
define i32 @foo_b(i32 %x) { %r = add i32 %x, 2
  ret i32 %r }
define i32 @foobar(i32 %x) { %r = add i32 %x, 3
  ret i32 %r }
define i32 @bar(i32 %x) { %r = add i32 %x, 4
  ret i32 %r }
define i32 @baz_x(i32 %x) { %r = add i32 %x, 5
  ret i32 %r }
define i32 @baz_y(i32 %x) { %r = add i32 %x, 6
  ret i32 %r }
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
