; x86-64 (System V) flavour: __int128 in consecutive registers (or on the stack), byval aggregates in the outgoing
; stack slots, the second half of a pair after a register boundary.
; RUN: llc -mtriple=cbc_x86_64-unknown-linux-gnu %s -o - | FileCheck %s

declare void @take(ptr byval([3 x i64]) align 8)

; x in ir1, the halves of a in ir2 (low) and ir3 (high).
define i64 @i128_after_long(i64 %x, i128 %a) {
; CHECK-LABEL: i128_after_long:
; CHECK: add.w64 ir1, ir1, ir3
; CHECK: add.w64 ir1, ir1, ir2
  %h = lshr i128 %a, 64
  %t = trunc i128 %h to i64
  %l = trunc i128 %a to i64
  %r = add i64 %x, %t
  %s = add i64 %r, %l
  ret i64 %s
}

; With five integer registers used, an __int128 goes to the stack (the sixth register stays free).
define i64 @i128_stack(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e, i128 %v, i64 %f) {
; CHECK-LABEL: i128_stack:
; CHECK: ld.raw.mem.64 {{ir[0-9]+}}, ir7, 0
; CHECK: ld.raw.mem.64 {{ir[0-9]+}}, ir7, 8
  %l = trunc i128 %v to i64
  %r = add i64 %l, %f
  ret i64 %r
}

; A byval argument is copied word by word into the outgoing slots.
define void @pass(ptr %p) {
; CHECK-LABEL: pass:
; CHECK: st.frame {{ir[0-9]+}}, 0
; CHECK: st.frame {{ir[0-9]+}}, 1
; CHECK: st.frame {{ir[0-9]+}}, 2
; CHECK: call.c take
  call void @take(ptr byval([3 x i64]) align 8 %p)
  ret void
}

; The callee's byval parameter is the address of the caller's slots.
define i64 @recv(ptr byval([3 x i64]) align 8 %p) {
; CHECK-LABEL: recv:
; CHECK: ld.raw.mem.64 ir1, ir7, 0
  %v = load i64, ptr %p
  ret i64 %v
}
