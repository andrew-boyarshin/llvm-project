; Instruction selection emits a real move for a truncation (and for extensions and freezes); once the register
; coalescer has put both operands in one register the move does nothing, and no instruction is emitted for it.
; A move between two registers stays.
; RUN: llc -march=cbc %s -o - | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "aarch64-unknown-linux-android23"

define i32 @trunc(i64 %x) {
; CHECK-LABEL: trunc:
; CHECK-NOT:   mov.W64
; CHECK:       ret.W64 ir1
  %t = trunc i64 %x to i32
  ret i32 %t
}

define i64 @second(i64 %a, i64 %b) {
; CHECK-LABEL: second:
; CHECK:       mov.W64 ir1, ir2
; CHECK-NEXT:  ret.W64 ir1
  ret i64 %b
}
