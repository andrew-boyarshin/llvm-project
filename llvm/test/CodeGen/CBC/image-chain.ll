; The pointers of the data image are fixed up at load time (agents/07 §5). One in an 8-byte aligned slot joins a chain
; that the loader walks (cbc.image.chain); the code no longer stores its address, so the function that it names is
; marked cbc-addr-taken to keep its stub. What does not fit stays on the older paths: a slot that is not 8-byte
; aligned, a function that is only declared (a native address), and every pointer when the image has no wrap.
; RUN: llc -march=cbc -filetype=obj -print-after=cbc-lower-globals %s -o /dev/null 2>&1 | FileCheck %s
; RUN: llc -march=cbc -filetype=obj -cbc-image-chain=false -print-after=cbc-lower-globals %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=OFF

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "aarch64-unknown-linux-android23"
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"cbc-wrap", i32 1}
@data = internal global [4 x i64] [i64 1, i64 2, i64 3, i64 4]
@tbl = internal constant [3 x ptr] [ptr @f, ptr @data, ptr getelementptr (i8, ptr @data, i64 16)]
@pk = internal global <{ i8, ptr, ptr }> <{ i8 1, ptr @g, ptr @data }>, align 1
@nat = internal constant [1 x ptr] [ptr @strlen]
declare i64 @strlen(ptr)
define internal i64 @f(i64 %x) {
  ret i64 %x
}
define internal i64 @g(i64 %x) {
  ret i64 %x
}
define i64 @__cbc_lib_start() {
  ret i64 0
}

define i64 @main() {
  %p = load ptr, ptr @tbl
  %r = call i64 %p(i64 5)
  %q = load ptr, ptr getelementptr (i8, ptr @pk, i64 1), align 1
  %s = call i64 %q(i64 %r)
  %n = load ptr, ptr @nat
  %l = call i64 %n(ptr @data)
  %t = add i64 %s, %l
  ret i64 %t
}

; CHECK:     define internal i64 @f(i64 %x) #[[ADDR:[0-9]+]] {
; CHECK:     define internal i64 @g(i64 %x) {
; CHECK:     define internal i64 @__cbc_image_init()
; CHECK-NOT: store ptr @f
; CHECK:     store ptr @strlen
; CHECK:     store ptr @g
; CHECK:     attributes #[[ADDR]] = { "cbc-addr-taken" }
; CHECK:     !cbc.image.chain = !{!{{[0-9]+}}}

; OFF:     define internal i64 @f(i64 %x) {
; OFF:     define internal i64 @__cbc_image_init()
; OFF:     store ptr @f
; OFF:     store ptr @g
; OFF-NOT: cbc.image.chain
