; REQUIRES: x86
;; Level 2 (agents/32): functions CBC cannot represent are compiled natively.
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llvm-as asm.ll -o asm.bc
; RUN: llvm-as intrin.ll -o intrin.bc
; RUN: llvm-as vecmain.ll -o vecmain.bc
; RUN: llvm-as bcasm.ll -o bcasm.bc

;; inline asm -> native; the caller stays bytecode.
; RUN: ld.lld --cbc asm.bc -shared --cbc-print-partition -o out.so > log1 2>&1 || true
; RUN: FileCheck %s --check-prefix=ASM < log1
; ASM: cbc-partition: has_asm native (automatic: inline assembly)
; ASM-NOT: cbc-partition: user native

;; x86 intrinsic inside an always_inline wrapper: the wrapper's callers are native.
; RUN: ld.lld --cbc intrin.bc -shared --cbc-print-partition -o out.so > log2 2>&1 || true
; RUN: FileCheck %s --check-prefix=INTRIN < log2
; INTRIN-DAG: cbc-partition: wrapper native (automatic: target intrinsic 'llvm.x86.sse.movmsk.ps')
; INTRIN-DAG: cbc-partition: caller native (automatic: inlines always_inline 'wrapper'

;; A vector signature forces main native, which is an error with the construct.
; RUN: not ld.lld --cbc vecmain.bc -shared -o out.so 2>&1 | FileCheck %s --check-prefix=VEC
; VEC: error: CBC: 'main' would have to be native because it calls

;; --cbc-fallback=error: no fallback, the construct is named.
; RUN: not ld.lld --cbc --cbc-fallback=error asm.bc -shared -o out.so 2>&1 | FileCheck %s --check-prefix=ERR
; ERR: unsupported IR in 'has_asm': inline assembly

;; Explicit bytecode mode is a violation even with fallback.
; RUN: not ld.lld --cbc bcasm.bc -shared -o out.so 2>&1 | FileCheck %s --check-prefix=BC
; BC: unsupported IR in 'bc_asm': inline assembly

#--- asm.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define i64 @has_asm(i64 %a) {
  %r = call i64 asm sideeffect "addq $$1, $0", "=r,0"(i64 %a)
  ret i64 %r
}
define i64 @user(i64 %a) {
  ret i64 %a
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
#--- intrin.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
declare i32 @llvm.x86.sse.movmsk.ps(<4 x float>)
define internal i32 @wrapper(ptr %p) alwaysinline {
  %v = load <4 x float>, ptr %p
  %m = call i32 @llvm.x86.sse.movmsk.ps(<4 x float> %v)
  ret i32 %m
}
define i32 @caller(ptr %p) {
  %m = call i32 @wrapper(ptr %p)
  ret i32 %m
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
#--- vecmain.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define <4 x float> @vadd(<4 x float> %a) "cbc-mode"="native" {
  ret <4 x float> %a
}
define i32 @main() {
  %r = call <4 x float> @vadd(<4 x float> zeroinitializer)
  ret i32 0
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
#--- bcasm.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define i64 @bc_asm(i64 %a) "cbc-mode"="bytecode" {
  %r = call i64 asm sideeffect "addq $$1, $0", "=r,0"(i64 %a)
  ret i64 %r
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
