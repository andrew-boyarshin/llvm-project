# REQUIRES: aarch64
## The trampoline stubs are 8 bytes (no `bti c`) when an extracted native input lacks BTI marking and -z force-bti is
## not given: the link then does not mark the product as guarded (agents/43 T1). Otherwise they keep `bti c` (16).
# RUN: rm -rf %t && split-file %s %t && cd %t
# RUN: mkdir libs && touch libs/libcbcengine.so libs/libm.so libs/libdl.so libs/libc.so
# RUN: llvm-as a.ll -o a.bc
# RUN: llvm-mc -filetype=obj -triple=aarch64-linux-android nat.s -o nat.o

## An input without BTI: 8-byte stubs, no bti, the descriptor says stride 8.
# RUN: ld.lld --cbc a.bc nat.o -shared -L libs -o a.so 2>&1 | FileCheck %s --check-prefix=WARN
# WARN: lacks BTI
# RUN: llvm-readelf -S -W a.so | FileCheck %s --check-prefix=SEC8
## two stubs (__cbc_lib_start and foo), 8 bytes each
# SEC8: .cbc.tramp PROGBITS {{[0-9a-f]+}} {{[0-9a-f]+}} 000010 00 AX 0 0 8
# RUN: llvm-objdump -d --section=.cbc.tramp a.so | FileCheck %s --check-prefix=STUB8 --implicit-check-not=bti
# STUB8: <__cbc_tramp_begin>:
# STUB8-NEXT: adr x9
# STUB8-NEXT: b {{.*}} <__cbc_universal_c2i>
# RUN: llvm-objdump -d a.so | FileCheck %s --check-prefix=SHIFT3
# SHIFT3: <__cbc_universal_c2i>:
# SHIFT3: lsr x9, x9, #3

## -z force-bti: the product is guarded whatever the input says, so the stubs keep `bti c` (16 bytes).
# RUN: ld.lld --cbc a.bc nat.o -shared -z force-bti -L libs -o b.so 2>&1 | FileCheck %s --check-prefix=WARN
# RUN: llvm-readelf -S -W b.so | FileCheck %s --check-prefix=SEC16
# SEC16: .cbc.tramp PROGBITS {{[0-9a-f]+}} {{[0-9a-f]+}} 000020 00 AX 0 0 16
# RUN: llvm-objdump -d --section=.cbc.tramp b.so | FileCheck %s --check-prefix=STUB16
# STUB16: <__cbc_tramp_begin>:
# STUB16-NEXT: bti c
# STUB16-NEXT: adr x9
# RUN: llvm-objdump -d b.so | FileCheck %s --check-prefix=SHIFT4
# SHIFT4: <__cbc_universal_c2i>:
# SHIFT4: lsr x9, x9, #4

#--- nat.s
.globl nat
.type nat,@function
nat:
  ret
#--- a.ll
target triple = "aarch64-unknown-linux-android24"
target datalayout = "e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"
declare i32 @nat(i32)
define i32 @foo(i32 %x) {
  %r = call i32 @nat(i32 %x)
  ret i32 %r }
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
