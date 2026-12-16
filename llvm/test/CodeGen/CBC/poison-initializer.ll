; Optimisations leave undef and poison in initializers, including in pointer fields. They have no bytes of their own
; in the data image and need no relocation.
; RUN: llc -march=cbc -filetype=obj %s -o /dev/null

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "aarch64-unknown-linux-android23"

@poison_field = global { i64, ptr } { i64 1, ptr poison }
@undef_field = global { i64, ptr } { i64 1, ptr undef }
@poison_element = global [2 x ptr] [ptr @poison_field, ptr poison]

define i32 @main() {
  %a = load ptr, ptr @poison_element
  %b = load i64, ptr @poison_field
  %c = load i64, ptr @undef_field
  %d = add i64 %b, %c
  %e = ptrtoint ptr %a to i64
  %f = add i64 %d, %e
  %r = trunc i64 %f to i32
  ret i32 %r
}

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
