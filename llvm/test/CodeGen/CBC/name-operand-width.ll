; The operand of call.c that names the callee is a padded ULEB. Its width follows from the string pool that the file
; writer lays out: three bytes while every name offset stays below 2 MiB, four up to 256 MiB, five beyond that.
; -cbc-name-operand-bytes overrides the choice. The call is 2 bytes plus the name operand.
; RUN: llc -march=cbc -filetype=obj -cbc-print-instructions=%t.auto %s -o /dev/null
; RUN: FileCheck %s --check-prefix=AUTO < %t.auto
; RUN: llc -march=cbc -filetype=obj -cbc-name-operand-bytes=5 -cbc-print-instructions=%t.five %s -o /dev/null
; RUN: FileCheck %s --check-prefix=FIVE < %t.five
; Names of 2.2 MB push the pool prefix past 2 MiB.
; RUN: %python %S/Inputs/long-callee-name.py > %t.big.ll
; RUN: llc -march=cbc -filetype=obj -cbc-print-instructions=%t.big %t.big.ll -o /dev/null
; RUN: FileCheck %s --check-prefix=BIG < %t.big

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "aarch64-unknown-linux-android23"

declare void @ext()

define void @caller() {
  call void @ext()
  ret void
}

define i32 @main() {
  call void @caller()
  ret i32 0
}

; AUTO: F{{.*}}caller
; AUTO: I{{[[:space:]]+}}5{{[[:space:]]+}}CALL{{[[:space:]]+}}@ext
; FIVE: F{{.*}}caller
; FIVE: I{{[[:space:]]+}}7{{[[:space:]]+}}CALL{{[[:space:]]+}}@ext
; BIG: F{{.*}}caller
; BIG: I{{[[:space:]]+}}6{{[[:space:]]+}}CALL
