// Constructors and destructors have two names (C1 -> C2, D1 -> D2 are aliases). A native function that constructs an
// object whose constructor is bytecode used to reference the alias name, which no stub provided.
#include <stdio.h>
struct S {
  [[clang::cbc(bytecode)]] S();
  [[clang::cbc(bytecode)]] ~S();
  int v;
};
S::S() : v(7) {}
S::~S() { v = 0; }
[[clang::cbc(native)]] static int viaNative() {
  S s;
  return s.v;
}
int main() {
  if (viaNative() != 7) { puts("FAIL"); return 1; }
  puts("OK");
  return 0;
}
