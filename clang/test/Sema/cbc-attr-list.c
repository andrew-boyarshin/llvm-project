// A function made native by the mode list gets no -Wcbc-unsupported warning (Sema reads the list).
// RUN: echo '[native]' > %t.list && echo 'fun:listed_asm' >> %t.list && echo 'name:ns_listed' >> %t.list
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcbc -fcbc-fallback-error -fcbc-mode-list=%t.list -fsyntax-only -verify %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcbc -fcbc-fallback-error -fcbc-default-mode=native -fsyntax-only -verify=native %s
// native-no-diagnostics

void listed_asm(void) { __asm__ volatile("nop"); }
void plain_asm(void) { __asm__ volatile("nop"); } // expected-warning {{inline assembly is not available in CBC code}}
