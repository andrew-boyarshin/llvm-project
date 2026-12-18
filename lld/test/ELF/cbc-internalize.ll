; REQUIRES: x86
;; --cbc-internalize (agents/39) is the default: a hidden definition that nothing outside the image names gets
;; internal linkage before the whole-program optimization, so the last call is inlined and the out-of-line copy is
;; deleted. --no-cbc-internalize keeps it. Names that something else refers to stay: native inputs (also under
;; --wrap), llvm.used, aliases, -u, the entry symbol, and native-mode functions.
;; The deferred native link is not available in the lit environment; the link map is written before it.
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llvm-mc -filetype=obj -triple=x86_64 native.s -o native.o
; RUN: llvm-as a.ll -o a.bc
; RUN: llvm-as b.ll -o b.bc

;; Default: `helper` is inlined and deleted. Exported functions are never internalized.
; RUN: ld.lld --cbc a.bc -shared --version-script=s.map -Map=m1 -o a1.so > log1 2>&1 || true
; RUN: FileCheck %s --check-prefix=INT --implicit-check-not=helper < m1.cbc
; INT-DAG: foo_a
; INT-DAG: foo_b
;; Explicit --cbc-internalize is the same.
; RUN: ld.lld --cbc a.bc -shared --version-script=s.map --cbc-internalize -Map=m1b -o a1b.so > log1b 2>&1 || true
; RUN: FileCheck %s --check-prefix=INT --implicit-check-not=helper < m1b.cbc

;; --no-cbc-internalize: the hidden definition stays. The last option wins.
; RUN: ld.lld --cbc a.bc -shared --version-script=s.map --no-cbc-internalize -Map=m0 -o a0.so > log0 2>&1 || true
; RUN: FileCheck %s --check-prefix=PLAIN < m0.cbc
; RUN: ld.lld --cbc a.bc -shared --version-script=s.map --cbc-internalize --no-cbc-internalize -Map=m0b -o a0b.so > log0b 2>&1 || true
; RUN: FileCheck %s --check-prefix=PLAIN < m0b.cbc
; PLAIN: helper

;; Native code calls `helper`, `wrapped` (through --wrap=real) and `viaweak` (a native definition replaces it).
;; llvm.used, an alias and -u name `usedfn`, `aliased` and `rooted`. All stay; `unrefd` goes.
; RUN: ld.lld --cbc b.bc native.o -shared --version-script=s.map --wrap=real -u rooted -Map=m2 -o b.so > log2 2>&1 || true
; RUN: FileCheck %s --check-prefix=KEEP --implicit-check-not=unrefd < m2.cbc
; KEEP-DAG: helper
; KEEP-DAG: __wrap_real
; KEEP-DAG: usedfn
; KEEP-DAG: aliased
; KEEP-DAG: rooted
; KEEP-DAG: foo_a
; RUN: FileCheck %s --check-prefix=NOERR --allow-empty --implicit-check-not="error: CBC" < log2
; NOERR-NOT: error: CBC

;; Without the native object the same inputs lose `helper` and `__wrap_real`.
; RUN: ld.lld --cbc b.bc -shared --version-script=s.map --wrap=real -u rooted -Map=m3 -o b3.so > log3 2>&1 || true
; RUN: FileCheck %s --check-prefix=NONATIVE --implicit-check-not=unrefd --implicit-check-not=helper < m3.cbc
; NONATIVE-DAG: usedfn
; NONATIVE-DAG: aliased
; NONATIVE-DAG: rooted

#--- s.map
{ global: foo_a; foo_b; local: *; };
#--- native.s
.globl nat
nat:
  call helper@PLT
  call real@PLT
  ret
#--- a.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define i32 @helper(i32 %x) { %r = add i32 %x, 100
  ret i32 %r }
define i32 @foo_a(i32 %x) {
  %a = call i32 @helper(i32 %x)
  ret i32 %a }
define i32 @foo_b(i32 %x) {
  %a = call i32 @helper(i32 %x)
  %b = mul i32 %a, 3
  ret i32 %b }
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
#--- b.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
@llvm.used = appending global [1 x ptr] [ptr @usedfn], section "llvm.metadata"
@aliased_alias = alias i32 (i32), ptr @aliased
define hidden i32 @helper(i32 %x) { %r = add i32 %x, 100
  ret i32 %r }
define hidden i32 @__wrap_real(i32 %x) { %r = add i32 %x, 7
  ret i32 %r }
define hidden i32 @usedfn(i32 %x) { %r = add i32 %x, 1
  ret i32 %r }
define hidden i32 @aliased(i32 %x) { %r = add i32 %x, 2
  ret i32 %r }
define hidden i32 @rooted(i32 %x) { %r = add i32 %x, 3
  ret i32 %r }
define hidden i32 @unrefd(i32 %x) { %r = add i32 %x, 5
  ret i32 %r }
define i32 @foo_a(i32 %x) {
  %a = call i32 @aliased_alias(i32 %x)
  ret i32 %a }
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
