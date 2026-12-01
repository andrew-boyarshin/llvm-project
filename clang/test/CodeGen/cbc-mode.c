// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcbc -emit-llvm -o - %s | FileCheck %s
// RUN: echo '[native]' > %t.list && echo 'fun:listed' >> %t.list && echo '[bytecode]' >> %t.list && echo 'fun:forced_bc' >> %t.list
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcbc -fcbc-mode-list=%t.list -emit-llvm -o - %s | FileCheck %s --check-prefix=LIST
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -emit-llvm -o - %s | FileCheck %s --check-prefix=PLAIN

[[clang::cbc(native)]] void nat(void) {}
[[clang::cbc(bytecode)]] void bc(void) {}
void listed(void) {}
[[clang::cbc(native)]] void forced_bc(void) {}
void plain(void) {}
[[clang::cbc(native)]] void decl_only(void);
void use(void) { decl_only(); }

// CHECK: define {{.*}}void @nat(){{.*}} #[[NAT:[0-9]+]]
// CHECK: define {{.*}}void @bc(){{.*}} #[[BC:[0-9]+]]
// CHECK: define {{.*}}void @plain(){{.*}} #[[PL:[0-9]+]]
// CHECK-DAG: attributes #[[NAT]] = {{.*}}"cbc-mode"="native"
// CHECK-DAG: attributes #[[BC]] = {{.*}}"cbc-mode"="bytecode"
// CHECK-DAG: !cbc.mode.decls = !{![[D:[0-9]+]]}
// CHECK-DAG: ![[D]] = !{!"decl_only", !"native", !"{{.*}}cbc-mode.c"}

// LIST: define {{.*}}void @listed(){{.*}} #[[L:[0-9]+]]
// LIST: define {{.*}}void @forced_bc(){{.*}} #[[F:[0-9]+]]
// LIST-DAG: attributes #[[L]] = {{.*}}"cbc-mode"="native"
// LIST-DAG: attributes #[[F]] = {{.*}}"cbc-mode"="bytecode"

// PLAIN-NOT: "cbc-mode"
