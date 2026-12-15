; REQUIRES: x86
;; [native-hint] makes functions native when the partition allows it and leaves
;; them bytecode, without an error, when it does not.
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llvm-as a.ll -o a.bc
; RUN: ld.lld --cbc --cbc-native-remarks --cbc-mode-list=hint.list a.bc -shared -o out.so > log 2>&1 || true
; RUN: FileCheck %s < log
; CHECK-NOT: error:{{.*}}has no stub
; CHECK-NOT: error: CBC
; CHECK-DAG: remark: 'plain' compiled as native code (mode list {{.*}}hint.list:2) [-Rcbc-native]
; CHECK-DAG: remark: 'eh' stays bytecode (native hint withdrawn: contains C++ exception handling) [-Rcbc-native]
; CHECK-DAG: remark: 'vec' stays bytecode (native hint withdrawn: has a signature that cannot cross the boundary) [-Rcbc-native]
; CHECK-NOT: compiled as native code{{.*}}'eh'

;; The same function in [native] is an error.
; RUN: ld.lld --cbc --cbc-mode-list=hard.list a.bc -shared -o out.so > log2 2>&1 || true
; RUN: FileCheck %s --check-prefix=HARD < log2
; HARD: error: CBC: 'eh': native functions cannot contain C++ exception handling

;; A hint does not override the source attribute.
; RUN: ld.lld --cbc --cbc-native-remarks --cbc-mode-list=attr.list a.bc -shared -o out.so > log3 2>&1 || true
; RUN: FileCheck %s --check-prefix=ATTR < log3
; ATTR-NOT: 'bc' compiled as native code

;; Native data that names a variable shared with bytecode is shared itself.
; RUN: llvm-as d.ll -o d.bc
; RUN: ld.lld --cbc --cbc-native-remarks --cbc-print-partition --cbc-mode-list=data.list d.bc -shared -o out.so > log4 2>&1 || true
; RUN: FileCheck %s --check-prefix=DATA < log4
; DATA-NOT: error:
; DATA: cbc-partition: global vt shared
; DATA: remark: 'usevt' compiled as native code

#--- hint.list
[native-hint]
fun:plain
fun:eh
fun:vec
fun:pers
#--- hard.list
[native]
fun:eh
#--- attr.list
[native-hint]
fun:bc
#--- data.list
[native]
fun:usevt
#--- a.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
declare i32 @__gxx_personality_v0(...)
declare void @thrower()
define i64 @plain(i64 %x) {
  %r = add i64 %x, 1
  ret i64 %r
}
define void @eh() personality ptr @__gxx_personality_v0 {
entry:
  invoke void @thrower() to label %ok unwind label %lp
ok:
  ret void
lp:
  %l = landingpad { ptr, i32 } cleanup
  resume { ptr, i32 } %l
}
define i64 @pers(i64 %x) personality ptr @__gxx_personality_v0 {
  ret i64 %x
}
define <8 x i32> @vec(<8 x i32> %a) {
  ret <8 x i32> %a
}
define void @bc() "cbc-mode"="bytecode" {
  ret void
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
#--- d.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
@shared = global i64 1
@vt = global { ptr } { ptr @shared }
define ptr @usevt() {
  ret ptr @vt
}
define i64 @usebyte() {
  %v = load i64, ptr @shared
  ret i64 %v
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
