; REQUIRES: x86
;; A native loop that calls bytecode on every iteration is reported.
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llvm-as hot.ll -o hot.bc
; RUN: ld.lld --cbc hot.bc -shared -o out.so > log 2>&1 || true
; RUN: FileCheck %s < log
; CHECK: warning: CBC: native function 'hot' calls bytecode function 'leaf' inside a loop{{.*}}[-Wcbc-native-hot]
; RUN: ld.lld --cbc --no-cbc-warn-native-hot hot.bc -shared -o out.so > log2 2>&1 || true
; RUN: FileCheck %s --check-prefix=QUIET --allow-empty < log2
; QUIET-NOT: cbc-native-hot

;; --cbc-native-remarks (-Rcbc-native).
; RUN: ld.lld --cbc --cbc-native-remarks hot.bc -shared -o out.so > log3 2>&1 || true
; RUN: FileCheck %s --check-prefix=REMARK < log3
; REMARK-DAG: remark: 'hot' compiled as native code (attribute) [-Rcbc-native]
; REMARK-DAG: remark: native function 'hot' calls bytecode function 'leaf' through a stub (slow path) [-Rcbc-native]

#--- hot.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define i64 @leaf(i64 %x) noinline {
  %r = add i64 %x, 1
  ret i64 %r
}
define i64 @hot(i64 %n) "cbc-mode"="native" {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %s = phi i64 [ 0, %entry ], [ %s.next, %loop ]
  %s.next = call i64 @leaf(i64 %s)
  %i.next = add i64 %i, 1
  %c = icmp ult i64 %i.next, %n
  br i1 %c, label %loop, label %exit
exit:
  ret i64 %s.next
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
