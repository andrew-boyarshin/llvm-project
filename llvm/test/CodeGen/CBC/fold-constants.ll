; Constants with the same initializer get one copy in the data image when nothing can tell them apart: they are
; local or hidden (no other image names them) and unnamed_addr (their address is not significant). The copy has the
; largest alignment of the group. A table that pointed at two folded copies then equals another table, which folds on
; the next round. A constant that is visible outside or whose address matters keeps its own copy.
; -cbc-fold-constants=false keeps them all.
; RUN: llc -march=cbc -filetype=obj -cbc-print-globals=%t.on %s -o /dev/null
; RUN: FileCheck %s --check-prefix=ON < %t.on
; RUN: llc -march=cbc -filetype=obj -cbc-fold-constants=false -cbc-print-globals=%t.off %s -o /dev/null
; RUN: FileCheck %s --check-prefix=OFF < %t.off

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "aarch64-unknown-linux-android23"
@a = hidden unnamed_addr constant [4 x i64] [i64 1, i64 2, i64 3, i64 4]
@b = hidden unnamed_addr constant [4 x i64] [i64 1, i64 2, i64 3, i64 4]
@c = internal unnamed_addr constant [4 x i64] [i64 1, i64 2, i64 3, i64 4], align 32
@d = hidden unnamed_addr constant [4 x i64] [i64 1, i64 2, i64 3, i64 5]
@e = hidden constant [4 x i64] [i64 1, i64 2, i64 3, i64 4]
@f = constant [4 x i64] [i64 1, i64 2, i64 3, i64 4]
@t = hidden unnamed_addr constant [2 x ptr] [ptr @a, ptr @b]
@u = hidden unnamed_addr constant [2 x ptr] [ptr @c, ptr @c]
define i64 @main() {
  %x = load i64, ptr @b
  %y = load i64, ptr @c
  %z = load i64, ptr @d
  %w = load ptr, ptr @t
  %v = load ptr, ptr @u
  %p = ptrtoint ptr %w to i64
  %q = ptrtoint ptr %v to i64
  %s = add i64 %x, %y
  %r = add i64 %s, %z
  %r2 = add i64 %r, %p
  %r3 = add i64 %r2, %q
  ret i64 %r3
}

; @a, @b and @c fold into @a, which takes @c's alignment of 32. @t and @u become equal and fold into @t. @d differs,
; @e has a significant address and @f is visible outside the image: all three stay.
; ON:      {{^}}0{{[[:space:]]+}}32{{[[:space:]]+}}32{{[[:space:]]+}}1{{[[:space:]]+}}1{{[[:space:]]+}}0{{[[:space:]]+}}a
; ON-NEXT: {{[[:space:]]+}}d
; ON-NEXT: {{[[:space:]]+}}e
; ON-NEXT: {{[[:space:]]+}}f
; ON-NEXT: {{[[:space:]]+}}16{{[[:space:]]+}}8{{[[:space:]]+}}1{{[[:space:]]+}}1{{[[:space:]]+}}0{{[[:space:]]+}}t
; ON-NOT:  {{[[:space:]]}}b{{$}}
; ON-NOT:  {{[[:space:]]}}c{{$}}
; ON-NOT:  {{[[:space:]]}}u{{$}}
; OFF-DAG: {{[[:space:]]}}a{{$}}
; OFF-DAG: {{[[:space:]]}}b{{$}}
; OFF-DAG: {{[[:space:]]}}c{{$}}
; OFF-DAG: {{[[:space:]]}}d{{$}}
; OFF-DAG: {{[[:space:]]}}e{{$}}
; OFF-DAG: {{[[:space:]]}}f{{$}}
; OFF-DAG: {{[[:space:]]}}t{{$}}
; OFF-DAG: {{[[:space:]]}}u{{$}}
