// Without -fcbc the attribute is accepted and ignored.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fsyntax-only -verify %s
// expected-no-diagnostics
[[clang::cbc(native)]] int main(void) { return 0; }
[[clang::cbc(bytecode)]] void f(void) { __asm__ volatile("nop"); }
[[clang::cbc(auto)]] void g(void);
