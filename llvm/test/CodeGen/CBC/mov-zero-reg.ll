; `mov d, 0` is encoded as a move from the zero register irz, two bytes (opcode, registers) instead of three
; (opcode, register and low immediate nibble, signed LEB128). The engine's register file starts zeroed and nothing
; writes irz (the backend reserves it), so the move leaves 0 in d. Other constants keep the immediate form.
; -cbc-mov-zero-reg=false restores the three-byte encoding.
; RUN: llc -march=cbc -filetype=obj -cbc-print-instructions=%t.on %s -o /dev/null
; RUN: FileCheck %s --check-prefix=ON < %t.on
; RUN: llc -march=cbc -filetype=obj -cbc-mov-zero-reg=false -cbc-print-instructions=%t.off %s -o /dev/null
; RUN: FileCheck %s --check-prefix=OFF < %t.off

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "aarch64-unknown-linux-android23"

define i64 @zero() {
  ret i64 0
}

define i64 @seven() {
  ret i64 7
}

define i32 @main() {
  %a = call i64 @zero()
  %b = call i64 @seven()
  %c = add i64 %a, %b
  %d = trunc i64 %c to i32
  ret i32 %d
}

; ON: F{{.*}}zero
; ON: I{{[[:space:]]+}}2{{[[:space:]]+}}MOV64ri
; ON: F{{.*}}seven
; ON: I{{[[:space:]]+}}3{{[[:space:]]+}}MOV64ri
; OFF: F{{.*}}zero
; OFF: I{{[[:space:]]+}}3{{[[:space:]]+}}MOV64ri
; OFF: F{{.*}}seven
; OFF: I{{[[:space:]]+}}3{{[[:space:]]+}}MOV64ri
