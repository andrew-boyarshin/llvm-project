; AArch64 (Android) CBC flavour: IR shapes produced by clang for AAPCS64
; (agents/28-aarch64-flavour-plan.md). The module carries the "CBC" flag that
; `clang -fcbc` sets, so llc selects the CBC backend with -march=cbc.
; RUN: llc -march=cbc %s -o - | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "aarch64-unknown-linux-android23"

%struct.S = type { i64, i64, i64 }
%struct.H = type { double, double, double, double }

; A 16-byte aggregate is coerced to [2 x i64] and arrives in two integer registers.
define i64 @sum2([2 x i64] %p.coerce) {
; CHECK-LABEL: sum2:
; CHECK: add.w64 ir1, {{ir[12]}}, {{ir[12]}}
  %p.coerce.fca.0.extract = extractvalue [2 x i64] %p.coerce, 0
  %p.coerce.fca.1.extract = extractvalue [2 x i64] %p.coerce, 1
  %add = add nsw i64 %p.coerce.fca.1.extract, %p.coerce.fca.0.extract
  ret i64 %add
}

; A larger aggregate is returned through an sret pointer, which AArch64 passes in x8 (ir9).
define void @mk(ptr noalias sret(%struct.S) align 8 %agg.result, i64 %x) {
; CHECK-LABEL: mk:
; CHECK: st.raw.mem.64 {{ir[0-9]+}}, ir9, 16
; CHECK: st.raw.mem.64 ir1, ir9, 0
  %b = getelementptr inbounds i8, ptr %agg.result, i64 8
  %c = getelementptr inbounds i8, ptr %agg.result, i64 16
  %x1 = add i64 %x, 1
  %x2 = add i64 %x, 2
  store i64 %x, ptr %agg.result
  store i64 %x1, ptr %b
  store i64 %x2, ptr %c
  ret void
}

; An HFA of four doubles comes back in d0..d3 like the host C ABI says (fr0..fr3).
define %struct.H @mkh(double %x) {
; CHECK-LABEL: mkh:
; CHECK: fmov.W64 fr1, fr0
; CHECK: fmov.W64 fr3, fr0
; CHECK: fret.W64 fr0
  %a = insertvalue %struct.H poison, double %x, 0
  %b = insertvalue %struct.H %a, double %x, 1
  %c = insertvalue %struct.H %b, double %x, 2
  %d = insertvalue %struct.H %c, double %x, 3
  ret %struct.H %d
}

; An HFA of floats that does not fit in the remaining registers goes on the stack in its memory layout, like the host
; ABI says: %p at 0 and 4, %q at 8, 12 and 16 (rounded up to 24), %last in the slot at 24.
define float @take_hfa(float %a0, float %a1, float %a2, float %a3, float %a4, float %a5, float %a6, [2 x float] %p, [3 x float] %q, float %last) {
; CHECK-LABEL: take_hfa:
; CHECK: ld.raw.mem.64 {{ir[0-9]+}}, ir10, 0
; CHECK: lsri.w64 {{ir[0-9]+}}, {{ir[0-9]+}}, 32
; CHECK: ld.raw.mem.64 {{ir[0-9]+}}, ir10, 16
; CHECK: ld.raw.mem.64 {{ir[0-9]+}}, ir10, 24
; CHECK: fret
  %p1 = extractvalue [2 x float] %p, 1
  %q2 = extractvalue [3 x float] %q, 2
  %s = fadd float %p1, %q2
  %t = fadd float %s, %last
  ret float %t
}

declare float @ext_hfa(float, float, float, float, float, float, float, [2 x float], [3 x float], float)
define float @give_hfa(float %x, [2 x float] %p, [3 x float] %q) {
; CHECK-LABEL: give_hfa:
; CHECK: or.w64
; CHECK: or.w64
; CHECK-DAG: st.frame {{ir[0-9]+}}, 0
; CHECK-DAG: st.frame {{ir[0-9]+}}, 1
; CHECK-DAG: st.frame {{ir[0-9]+}}, 2
; CHECK-DAG: st.frame {{ir[0-9]+}}, 3
; CHECK: //call.c ext_hfa
  %r = call float @ext_hfa(float %x, float %x, float %x, float %x, float %x, float %x, float %x, [2 x float] %p, [3 x float] %q, float %x)
  ret float %r
}

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
