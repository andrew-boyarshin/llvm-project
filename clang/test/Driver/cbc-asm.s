// Assembling is not an LTO action: -fcbc on an assembly input still yields an
// ELF object and never reaches -cc1as with -flto (agents/30 §2.1).
// RUN: %clang --target=x86_64-unknown-linux-gnu -fcbc -c -### %s 2>&1 | FileCheck %s
// CHECK: "-cc1as"
// CHECK-NOT: "-flto
// CHECK-NOT: "-emit-llvm-bc"
  .text
  ret
