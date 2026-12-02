// A vtable that only native code uses is cloned into the native part; its slots name bytecode functions, which need
// native-to-bytecode stubs. (std::function<...> in a native NEON function did this: undefined hidden symbols.)
#include <stdio.h>
struct Base {
  virtual ~Base() {}
  virtual int f(int x) const { return x + 1; }
};
struct Derived : Base {
  [[clang::cbc(bytecode)]] int f(int x) const override { return x * 3; }
};
[[clang::cbc(native)]] static int viaNative(int x) {
  Derived d;               // vtable of Derived: used only here
  const Base &b = d;
  return b.f(x);
}
int main() {
  if (viaNative(14) != 42) { puts("FAIL"); return 1; }
  puts("OK");
  return 0;
}
