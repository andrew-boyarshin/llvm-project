// CBC has no vector registers and an empty <arm_neon.h>: the AArch64 vector feature macros must not be defined, so
// that portable code selects its scalar paths.
// RUN: %clang -target aarch64-linux-android23 -fcbc -dM -E -x c %s | FileCheck %s
// RUN: %clang -target aarch64-linux-android23 -dM -E -x c %s | FileCheck %s --check-prefix=NATIVE

// CHECK: #define __CBC__ 1
// CHECK-NOT: #define __ARM_NEON
// CHECK-NOT: #define __ARM_FEATURE_FP16_VECTOR_ARITHMETIC
// NATIVE: #define __ARM_NEON 1
