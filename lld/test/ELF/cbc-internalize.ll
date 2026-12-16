; REQUIRES: x86
;; --cbc-internalize (agents/47): the version script makes `helper` hidden; with the option it gets internal
;; linkage before the whole-program optimization, so the call is inlined and the out-of-line copy is deleted.
;; Without it the hidden definition stays. The deferred native link is not available in the lit environment; the
;; link map is written before it.
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llvm-as a.ll -o a.bc
; RUN: ld.lld --cbc a.bc -shared --version-script=s.map -Map=m0 -o a0.so > log0 2>&1 || true
; RUN: FileCheck %s --check-prefix=PLAIN < m0.cbc
; PLAIN: helper
; RUN: ld.lld --cbc a.bc -shared --version-script=s.map --cbc-internalize -Map=m1 -o a1.so > log1 2>&1 || true
; RUN: FileCheck %s --check-prefix=INT --implicit-check-not=helper < m1.cbc
; INT-DAG: foo_a
; INT-DAG: foo_b
;; Exported functions are never internalized.
; RUN: grep -q foo_a m1.cbc

#--- s.map
{ global: foo_a; foo_b; local: *; };
#--- a.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define i32 @helper(i32 %x) { %r = add i32 %x, 100
  ret i32 %r }
define i32 @foo_a(i32 %x) {
  %a = call i32 @helper(i32 %x)
  ret i32 %a }
define i32 @foo_b(i32 %x) {
  %a = call i32 @helper(i32 %x)
  %b = mul i32 %a, 3
  ret i32 %b }
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
