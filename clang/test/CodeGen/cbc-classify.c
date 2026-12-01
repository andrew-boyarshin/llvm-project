// Level 2: the classifier runs at -c before the inliner, at every -O level.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcbc -O0 -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcbc -O2 -emit-llvm -o - %s | FileCheck %s --check-prefix=O2
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcbc -fcbc-fallback-error -O2 -emit-llvm -o - %s | FileCheck %s --check-prefix=ERR

static inline unsigned long rdtsc(void) {
  unsigned lo, hi;
  __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
  return ((unsigned long)hi << 32) | lo;
}
unsigned long user(void) { return rdtsc(); }

// The helper is native and is not inlined into the bytecode caller.
// CHECK: define {{.*}}@user(){{.*}} #[[U:[0-9]+]]
// CHECK: call {{.*}}@rdtsc()
// CHECK: define {{.*}}@rdtsc(){{.*}} #[[R:[0-9]+]]
// CHECK: attributes #[[U]] = { {{[^}]*}} }
// CHECK-NOT: attributes #[[U]] = {{.*}}"cbc-mode"
// CHECK: attributes #[[R]] = {{.*}}"cbc-auto"="inline assembly"{{.*}}"cbc-mode"="native"

// O2: define {{.*}}@user(){{.*}}
// O2: call {{.*}}@rdtsc()

// With fallback=error nothing is marked.
// ERR-NOT: "cbc-mode"="native"
