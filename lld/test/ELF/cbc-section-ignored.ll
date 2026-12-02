; REQUIRES: x86
;; A CBC image has no sections: __start_<name> / __stop_<name> cannot be defined (agents/36 D3).
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llvm-as a.ll -o a.bc
; RUN: ld.lld --cbc a.bc -shared -o out.so > log 2>&1 || true
; RUN: FileCheck %s --implicit-check-not="warning: CBC" < log
; CHECK: warning: CBC: '__start_myset' enumerates a section, but a CBC image has no sections, so the symbol is not defined [-Wcbc-section-ignored]
; CHECK: warning: CBC: '__stop_myset' enumerates a section{{.*}}[-Wcbc-section-ignored]

#--- a.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
@__start_myset = external global i8
@__stop_myset = external global i8
define i64 @count() {
  %b = ptrtoint ptr @__start_myset to i64
  %e = ptrtoint ptr @__stop_myset to i64
  %d = sub i64 %e, %b
  ret i64 %d
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
