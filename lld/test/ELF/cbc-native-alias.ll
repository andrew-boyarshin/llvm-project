; REQUIRES: x86
;; An alias of a native function (a constructor's C1 name) moves into the native part with its aliasee; it used
;; to be left in the bytecode module pointing at a function without a body (agents/31 §5.7).
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llvm-as a.ll -o a.bc
; RUN: ld.lld --cbc a.bc -shared --cbc-save-native=nat -o a.so > log 2>&1 || true
; RUN: FileCheck %s --check-prefix=NAT < nat.ll
; NAT-DAG: @_ZN1SC1Ei = {{.*}}alias void (ptr, i32), ptr @__cbc_nat._ZN1SC2Ei
; NAT-DAG: define {{.*}}void @__cbc_nat._ZN1SC2Ei(
;; Nothing in the log says the partition produced invalid IR or an undefined native reference.
; RUN: FileCheck %s --check-prefix=LOG --allow-empty < log
; LOG-NOT: internal error
; LOG-NOT: which has no stub

#--- a.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
@_ZN1SC1Ei = unnamed_addr alias void (ptr, i32), ptr @_ZN1SC2Ei
define void @_ZN1SC2Ei(ptr %this, i32 %x) unnamed_addr "cbc-mode"="native" {
  store i32 %x, ptr %this
  ret void
}
define i32 @user(i32 %x) {
  %s = alloca i32
  call void @_ZN1SC1Ei(ptr %s, i32 %x)
  %v = load i32, ptr %s
  ret i32 %v
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
