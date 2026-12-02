; REQUIRES: x86
;; --gc-sections for a CBC link (agents/36 D3): what no root reaches is removed. Roots are the exported (default
;; visibility) definitions, main, runtime libcall names, llvm.used, -u symbols, symbols that native inputs reference,
;; and constructors; a constructor tied to a variable without a comdat lives exactly when the variable does, one tied
;; to a comdat variable always runs (as in a native link). Only the CBC link's own output is checked: the deferred
;; native link needs the engine libraries.
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llvm-mc -filetype=obj -triple=x86_64 native.s -o native.o
; RUN: llvm-as a.ll -o a.bc
; RUN: ld.lld --cbc a.bc native.o -shared --gc-sections --print-gc-sections=gc.txt -u rooted_by_u -o out.so > log 2>&1 || true
; RUN: FileCheck %s --check-prefix=REMOVED --implicit-check-not="removing unused definition" < gc.txt
; REMOVED-DAG: removing unused definition dead
; REMOVED-DAG: removing unused definition dead_callee
; REMOVED-DAG: removing unused definition tied_dead
; REMOVED-DAG: removing unused definition init_tied_dead
; RUN: FileCheck %s --check-prefix=NOERR --allow-empty --implicit-check-not="error: CBC" < log
; NOERR-NOT: error: CBC

;; Without --gc-sections nothing is removed.
; RUN: ld.lld --cbc a.bc native.o -shared --print-gc-sections=gc2.txt -o out2.so > log2 2>&1 || true
; RUN: not test -s gc2.txt

;; A version script makes a default-visibility definition local: it stops being a root.
; RUN: echo '{ global: exported_fn; local: *; };' > script.map
; RUN: ld.lld --cbc a.bc native.o -shared --gc-sections --version-script=script.map --print-gc-sections=gc3.txt -o out3.so > log3 2>&1 || true
; RUN: FileCheck %s --check-prefix=SCRIPT < gc3.txt
; SCRIPT-DAG: removing unused definition exported_unlisted
; SCRIPT-DAG: removing unused definition dead
; SCRIPT-NOT: removing unused definition exported_fn

#--- native.s
.globl nat_calls_cbc
nat_calls_cbc:
  call from_native@PLT
  ret
#--- a.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"

@llvm.global_ctors = appending global [4 x { i32, ptr, ptr }] [
  { i32, ptr, ptr } { i32 65535, ptr @init_tied_dead, ptr @tied_dead },
  { i32, ptr, ptr } { i32 65535, ptr @init_tied_live, ptr @tied_live },
  { i32, ptr, ptr } { i32 65535, ptr @init_comdat, ptr @comdat_var },
  { i32, ptr, ptr } { i32 65535, ptr @init_plain, ptr null }]
@llvm.used = appending global [1 x ptr] [ptr @used_var], section "llvm.metadata"

$comdat_var = comdat any
@comdat_var = linkonce_odr hidden global i32 0, comdat
@tied_dead = internal global i32 0
@tied_live = internal global i32 0
@used_var = internal global i32 7
@counter = hidden global i32 0

define hidden void @init_tied_dead() { store i32 1, ptr @tied_dead
  ret void }
define hidden void @init_tied_live() { store i32 1, ptr @tied_live
  ret void }
define hidden void @init_comdat() { store i32 1, ptr @comdat_var
  ret void }
define hidden void @init_plain() { store i32 1, ptr @counter
  ret void }

;; roots
define i32 @main() {
  %l = load i32, ptr @tied_live
  call void @live_callee()
  ret i32 %l
}
define void @exported_fn() { ret void }
define void @exported_unlisted() { ret void }
define hidden void @memcpy() { ret void }
define hidden void @rooted_by_u() { ret void }
define hidden void @from_native() { ret void }
;; reached
define hidden void @live_callee() { ret void }
;; not reached
define hidden void @dead() { call void @dead_callee()
  ret void }
define hidden void @dead_callee() { ret void }

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
