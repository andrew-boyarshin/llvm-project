; A byte load zero-extends and the DAG knows it, also for a value that is compared in a later basic block (the chain of
; `&&` below becomes one block per comparison): no `and 0xff` is selected to zero-extend a compare operand.
; (Without the knowledge each comparison after the first masked its operand: 24 000 masks, 0.09 MiB, in keels.)
; RUN: llc -march=cbc %s -stop-after=finalize-isel -o - | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "aarch64-unknown-linux-android23"

declare void @sink(i64)

define void @chain(ptr %u) {
; CHECK-LABEL: name: chain
; CHECK:       LDRAW8
; CHECK-NOT:   AND
  %p0 = getelementptr inbounds nuw i8, ptr %u, i64 260
  %b0 = load i8, ptr %p0
  %c0 = icmp eq i8 %b0, 97
  %p1 = getelementptr inbounds nuw i8, ptr %u, i64 261
  %b1 = load i8, ptr %p1
  %c1 = icmp eq i8 %b1, 97
  %a1 = select i1 %c0, i1 %c1, i1 false
  %p2 = getelementptr inbounds nuw i8, ptr %u, i64 262
  %b2 = load i8, ptr %p2
  %c2 = icmp eq i8 %b2, 114
  %a2 = select i1 %a1, i1 %c2, i1 false
  %p3 = getelementptr inbounds nuw i8, ptr %u, i64 263
  %b3 = load i8, ptr %p3
  %c3 = icmp eq i8 %b3, 99
  %a3 = select i1 %a2, i1 %c3, i1 false
  %p4 = getelementptr inbounds nuw i8, ptr %u, i64 264
  %b4 = load i8, ptr %p4
  %c4 = icmp eq i8 %b4, 104
  %a4 = select i1 %a3, i1 %c4, i1 false
  %p5 = getelementptr inbounds nuw i8, ptr %u, i64 265
  %b5 = load i8, ptr %p5
  %c5 = icmp eq i8 %b5, 54
  %a5 = select i1 %a4, i1 %c5, i1 false
  %p6 = getelementptr inbounds nuw i8, ptr %u, i64 266
  %b6 = load i8, ptr %p6
  %c6 = icmp eq i8 %b6, 52
  %a6 = select i1 %a5, i1 %c6, i1 false
  br i1 %a6, label %t, label %f
t:
  call void @sink(i64 1)
  ret void
f:
  ret void
}

; There is no 16-bit load: a halfword is two byte loads, one shifted, and an `or`. Each byte load zero-extends, so
; neither is masked.
define i64 @half(ptr %p) {
; CHECK-LABEL: name: half
; CHECK:       LDRAW8
; CHECK:       LDRAW8
; CHECK-NOT:   AND
; CHECK:       SHL64ri
; CHECK-NEXT:  OR64rr
  %h = load i16, ptr %p, align 1
  %z = zext i16 %h to i64
  ret i64 %z
}
