# Prints a module whose callee has a name of 2.2 MB (name-operand-width.ll).
n = 'a' * 2200000
print('target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"')
print('target triple = "aarch64-unknown-linux-android23"')
print('declare void @' + n + '()')
print('define void @caller() {')
print('  call void @' + n + '()')
print('  ret void')
print('}')
print('define i32 @main() {')
print('  call void @caller()')
print('  ret i32 0')
print('}')
