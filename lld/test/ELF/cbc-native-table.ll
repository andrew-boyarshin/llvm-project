; REQUIRES: x86
;; The product's native symbol table (agents/34): the symbols CBC code uses that the product itself defines are
;; numbered, sorted by name, whatever their visibility. Symbols that are unused after optimization, symbols of other
;; libraries and the CBC image's own functions are not in it. The deferred native link needs the engine libraries, so
;; only what the CBC link prints is checked.
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llvm-mc -filetype=obj -triple=x86_64 native.s -o native.o
; RUN: llvm-as main.ll -o main.bc
; RUN: ld.lld --cbc main.bc native.o -shared --cbc-print-natives -o out.so > log 2>&1 || true
; RUN: FileCheck %s --implicit-check-not=cbc-native: < log
; CHECK:      cbc-native: #0 __cbc_nat.priv
; CHECK-NEXT: cbc-native: #1 nat_b
; CHECK-NEXT: cbc-native: #2 nat_data
; CHECK-NEXT: cbc-native: #3 nat_z

;; No native symbols: no table.
; RUN: llvm-as plain.ll -o plain.bc
; RUN: ld.lld --cbc plain.bc -shared --cbc-print-natives -o out2.so > log2 2>&1 || true
; RUN: FileCheck %s --check-prefix=NONE --implicit-check-not=cbc-native: --allow-empty < log2
; NONE-NOT: cbc-native

;; The table does not need dynamic symbols: nothing forces the native names into the dynamic symbol table.
; RUN: FileCheck %s --check-prefix=NOEXPORT --allow-empty < log
; NOEXPORT-NOT: error: CBC

#--- native.s
.globl nat_a
nat_a:
  ret
.globl nat_z
nat_z:
  ret
.globl nat_b
.hidden nat_b
nat_b:
  ret
.globl nat_unused
nat_unused:
  ret
.data
.globl nat_data
.hidden nat_data
nat_data:
  .long 1
#--- main.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
@nat_data = external global i32
declare void @nat_z()
declare void @nat_b()
declare void @nat_unused()
declare void @libc_fn()
define internal i32 @priv(i32 %x) noinline "cbc-mode"="native" {
  %r = add i32 %x, 1
  ret i32 %r
}
define i32 @user(i32 %x) {
  call void @nat_z()
  call void @nat_b()
  call void @libc_fn()
  %d = load i32, ptr @nat_data
  %p = call i32 @priv(i32 %x)
  %s = add i32 %d, %p
  ret i32 %s
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
#--- plain.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
declare void @libc_fn()
define void @f() {
  call void @libc_fn()
  ret void
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
