// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcbc -fsyntax-only -verify %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcbc -fcbc-fallback-error -fsyntax-only -verify=expected,err %s

[[clang::cbc(native)]] void a(void);
__attribute__((cbc(bytecode))) void b(void);
[[clang::cbc(auto)]] void c(void);

[[clang::cbc(native)]] void d(void);
[[clang::cbc(bytecode)]] void d(void); // expected-error {{'cbc(bytecode)' conflicts with the previous declaration's 'cbc(native)'}}
// expected-note@-2 {{previous attribute is here}}

// expected-error@+1 {{'main' is the CBC entry point and cannot be 'cbc(native)'}}
[[clang::cbc(native)]] int main(void) { return 0; }

// Inline asm in a native function is not diagnosed.
[[clang::cbc(native)]] void asm_native(void) { __asm__ volatile("nop"); }
// With native fallback (default) no warning; with -fcbc-fallback-error there is one.
void asm_plain(void) { __asm__ volatile("nop"); } // err-warning {{inline assembly is not available in CBC code}}

// An always_inline native function would be inlined into a caller that must stay bytecode.
[[clang::cbc(native)]] __attribute__((always_inline)) static inline int nat_inl(int x) { return x + 1; }
[[clang::cbc(bytecode)]] int bc_caller(int x) { return nat_inl(x); } // expected-error {{'nat_inl' is 'cbc(native)' and 'always_inline'}}
[[clang::cbc(native)]] int nat_caller(int x) { return nat_inl(x); }
int auto_caller(int x) { return nat_inl(x); } // the classifier makes this native: no error
