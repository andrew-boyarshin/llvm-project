; A CBC call and ld.fnptr name their target. Unnamed functions (for example the private copy that MergeFunctions
; makes of an interposable function) get a name before code generation. Object emission is what resolves the names;
; textual output does not support ld.fnptr.
; RUN: split-file %s %t
; RUN: llc -march=cbc %t/calls.ll -o - | FileCheck %s
; RUN: llc -march=cbc -filetype=obj %t/object.ll -o /dev/null

;--- calls.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "aarch64-unknown-linux-android23"

; CHECK: //CBC method [[FIRST:__unnamed_fn.*]]
define private i64 @0(i64 %x) noinline {
  %r = add i64 %x, 7
  ret i64 %r
}

; CHECK: //CBC method [[SECOND:__unnamed_fn.*]]
define private i64 @1(i64 %x) noinline {
  %r = add i64 %x, 9
  ret i64 %r
}

define i64 @call_first(i64 %x) {
; CHECK-LABEL: call_first:
; CHECK: //call.c [[FIRST]]
  %r = call i64 @0(i64 %x)
  ret i64 %r
}

define i64 @call_second(i64 %x) {
; CHECK-LABEL: call_second:
; CHECK: //call.c [[SECOND]]
  %r = call i64 @1(i64 %x)
  ret i64 %r
}

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}

;--- object.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "aarch64-unknown-linux-android23"

@address = global ptr null

define private i32 @0(i32 %x) noinline {
  %r = add i32 %x, 7
  ret i32 %r
}

define i32 @main() {
  store ptr @0, ptr @address
  %r = call i32 @0(i32 -7)
  ret i32 %r
}

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
