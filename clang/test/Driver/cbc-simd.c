// -fcbc-simd: native keeps the SIMD macros (default), portable hides them.
// RUN: %clang --target=aarch64-linux-android23 -fcbc -c -### %s 2>&1 | FileCheck %s --check-prefix=NATIVE
// RUN: %clang --target=aarch64-linux-android23 -fcbc -fcbc-simd=native -c -### %s 2>&1 | FileCheck %s --check-prefix=NATIVE
// NATIVE-NOT: "-fcbc-simd-portable"
// NATIVE-NOT: "-neon"
// RUN: %clang --target=aarch64-linux-android23 -fcbc -fcbc-simd=portable -c -### %s 2>&1 | FileCheck %s --check-prefix=PORTABLE
// PORTABLE: "-fcbc-simd-portable"
// PORTABLE: "-neon"
// RUN: %clang --target=x86_64-unknown-linux-gnu -fcbc -fcbc-simd=portable -c -### %s 2>&1 | FileCheck %s --check-prefix=X86
// X86: "-fcbc-simd-portable"
// X86-NOT: "-neon"
