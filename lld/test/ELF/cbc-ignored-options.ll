; REQUIRES: x86
;; Options the CBC link cannot honour are reported instead of silently dropped (agents/36 D1).
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llvm-as a.ll -o a.bc
; RUN: ld.lld --cbc a.bc -shared -soname=libx.so -Bsymbolic --exclude-libs=ALL -o x.so > x.log 2>&1 || true
; RUN: FileCheck %s < x.log
; CHECK-DAG: warning: --cbc: -soname is ignored
; CHECK-DAG: warning: --cbc: -Bsymbolic is ignored
; CHECK-DAG: warning: --cbc: --exclude-libs is ignored
; RUN: ld.lld --cbc a.bc -shared -o y.so > y.log 2>&1 || true
; RUN: FileCheck %s --check-prefix=NONE --allow-empty < y.log
; NONE-NOT: is ignored

#--- a.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define i32 @f(i32 %x) { %r = add i32 %x, 1
  ret i32 %r }
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
