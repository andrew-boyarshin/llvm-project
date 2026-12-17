; RET names the registers that carry the result and the engine reads only those, so a return no longer zeroes the
; result registers that carry nothing (a void function, the second register of a scalar, the float register of an
; integer result). -cbc-ret-no-fill=false restores the zero-fill. A two-register result keeps both registers.
; RUN: llc -march=cbc %s -o - | FileCheck %s
; RUN: llc -march=cbc -cbc-ret-no-fill=false %s -o - | FileCheck %s --check-prefix=FILL

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "aarch64-unknown-linux-android23"

define void @v(ptr %p) {
; CHECK-LABEL: v:
; CHECK:       st.raw.mem.32
; CHECK-NEXT:  ret.W64 ir1
; FILL-LABEL: v:
; FILL:       st.raw.mem.32
; FILL-NEXT:  mov.W64 ir1, 0
; FILL-NEXT:  mov.W64 ir2, ir1
; FILL-NEXT:  ret.W64 ir1
  store i32 1, ptr %p
  ret void
}

define i64 @i(i64 %x) {
; CHECK-LABEL: i:
; CHECK:       muli.w64 ir1, ir1, 3
; CHECK-NEXT:  ret.W64 ir1
; FILL-LABEL: i:
; FILL:       muli.w64 ir1, ir1, 3
; FILL-NEXT:  mov.W64 ir2, 0
; FILL-NEXT:  ret.W64 ir1
  %r = mul i64 %x, 3
  ret i64 %r
}

define double @f(double %x) {
; CHECK-LABEL: f:
; CHECK:       fbin.w64 fr0, fr0, fr1
; CHECK-NEXT:  fret.W64 fr0
; FILL-LABEL: f:
; FILL:       fbin.w64 fr0, fr0, fr1
; FILL-NEXT:  fmov.W64 fr1, 0
; FILL-NEXT:  fret.W64 fr0
  %r = fadd double %x, 1.0
  ret double %r
}

define { i64, i64 } @p(i64 %x) {
; Both halves are results: the second one is set and stays.
; CHECK-LABEL: p:
; CHECK:       mov.W64 ir2, 7
; CHECK-NEXT:  ret.W64 ir1
; FILL-LABEL: p:
; FILL:       mov.W64 ir2, 7
; FILL-NEXT:  ret.W64 ir1
  %a = insertvalue { i64, i64 } poison, i64 %x, 0
  %b = insertvalue { i64, i64 } %a, i64 7, 1
  ret { i64, i64 } %b
}
