# REQUIRES: x86
## Native (host ELF) inputs of a --cbc link: symbol rules of agents/30.
# RUN: rm -rf %t && split-file %s %t && cd %t
# RUN: llvm-mc -filetype=obj -triple=x86_64 hidden.s -o hidden.o
# RUN: llvm-mc -filetype=obj -triple=x86_64 dataref.s -o dataref.o
# RUN: llvm-mc -filetype=obj -triple=x86_64 callcb.s -o callcb.o
# RUN: llvm-as call_hidden.ll -o call_hidden.bc
# RUN: llvm-as data.ll -o data.bc
# RUN: llvm-as cb.ll -o cb.bc

## R1: CBC code references a hidden native symbol. It is reached through the host's native table (agents/34), so
## this is no longer an error. The deferred native link may fail in a test environment without the engine
## libraries; only the CBC link's own diagnostics are checked.
# RUN: ld.lld --cbc call_hidden.bc hidden.o -shared -o out.so > hlog 2>&1 || true
# RUN: FileCheck %s --check-prefix=HIDDEN --allow-empty --implicit-check-not="referenced from CBC code but is hidden" < hlog
# HIDDEN-NOT: error: CBC

## R3: native code references CBC data.
# RUN: not ld.lld --cbc data.bc dataref.o -shared -o out.so 2>&1 | FileCheck %s --check-prefix=DATA
# DATA: error: CBC: native object 'dataref.o' references CBC data 'g_cbc'

## R2: native code calls a CBC function; it gets a stub. The deferred native link
## may fail in a test environment without the engine libraries, so only the
## listing is checked.
# RUN: ld.lld --cbc --cbc-print-exports cb.bc callcb.o -shared -o out.so > log 2>&1 || true
# RUN: FileCheck %s --check-prefix=EXPORT < log
# EXPORT: cbc-export: cbc_cb hidden

#--- hidden.s
.globl nat_hidden
.hidden nat_hidden
nat_hidden:
  ret
#--- dataref.s
.globl read_g
read_g:
  movq g_cbc@GOTPCREL(%rip), %rax
  ret
#--- callcb.s
.globl nat_entry
nat_entry:
  call cbc_cb@PLT
  ret
#--- call_hidden.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
declare void @nat_hidden()
define i32 @main() {
  call void @nat_hidden()
  ret i32 0
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
#--- data.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
@g_cbc = global i64 5
define i32 @main() {
  ret i32 0
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
#--- cb.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define hidden i64 @cbc_cb() {
  ret i64 1
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
