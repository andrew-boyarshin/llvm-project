// -Rcbc-native reports which functions are compiled as native code and why.
// RUN: echo '[native]' > %t.list && echo 'fun:listed' >> %t.list
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcbc -fcbc-mode-list=%t.list -Rcbc-native -emit-llvm -o /dev/null %s 2>&1 | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcbc -fcbc-mode-list=%t.list -emit-llvm -o /dev/null %s 2>&1 | FileCheck %s --check-prefix=QUIET --allow-empty

[[clang::cbc(native)]] void attr_native(void) {} // CHECK: remark: 'attr_native' compiled as native code (attribute) [-Rcbc-native]
void listed(void) {}                              // CHECK: remark: 'listed' compiled as native code (mode list {{.*}}cbc-remark.c.tmp.list:2) [-Rcbc-native]
[[clang::cbc(bytecode)]] void bc(void) {}
// QUIET-NOT: remark
