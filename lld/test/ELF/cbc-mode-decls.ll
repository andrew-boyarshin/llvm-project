; REQUIRES: x86
;; agents/31 §4.3: modes declared in one file must agree with the definition.
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llvm-as decl_native.ll -o decl_native.bc
; RUN: llvm-as decl_bytecode.ll -o decl_bytecode.bc
; RUN: llvm-as def_plain.ll -o def_plain.bc
; RUN: llvm-as def_native.ll -o def_native.bc

;; declared native, defined without a mode
; RUN: not ld.lld --cbc decl_native.bc def_plain.bc -shared -o out.so 2>&1 | FileCheck %s --check-prefix=MISMATCH
; MISMATCH: error: CBC: 'f' is declared native in a.c but defined as bytecode (not marked native)

;; declared native, defined native: fine (the deferred link may still fail in a bare test environment)
; RUN: ld.lld --cbc decl_native.bc def_native.bc -shared -o out.so > ok.log 2>&1 || true
; RUN: FileCheck %s --check-prefix=OK --allow-empty < ok.log
; OK-NOT: is declared

;; declared bytecode, defined native
; RUN: not ld.lld --cbc decl_bytecode.bc def_native.bc -shared -o out.so 2>&1 | FileCheck %s --check-prefix=BC
; BC: error: CBC: 'f' is declared bytecode in b.c but defined as native

;; declared bytecode, no definition
; RUN: not ld.lld --cbc decl_bytecode.bc -shared -o out.so 2>&1 | FileCheck %s --check-prefix=UNDEF
; UNDEF: error: CBC: 'f' is declared 'cbc(bytecode)' in b.c but has no bytecode definition in this link

#--- decl_native.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
declare i64 @f(i64) "cbc-mode"="native"
define i64 @user(i64 %x) {
  %r = call i64 @f(i64 %x)
  ret i64 %r
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
!cbc.mode.decls = !{!1}
!1 = !{!"f", !"native", !"a.c"}
#--- decl_bytecode.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
declare i64 @f(i64) "cbc-mode"="bytecode"
define i64 @user(i64 %x) {
  %r = call i64 @f(i64 %x)
  ret i64 %r
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
!cbc.mode.decls = !{!1}
!1 = !{!"f", !"bytecode", !"b.c"}
#--- def_plain.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define i64 @f(i64 %x) {
  ret i64 %x
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
#--- def_native.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define i64 @f(i64 %x) "cbc-mode"="native" {
  ret i64 %x
}
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
