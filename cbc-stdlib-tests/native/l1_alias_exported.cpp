// An exported alias of a native function: the constructor's C1 name is exported (default visibility) and its C2
// body is native. The alias moves into the native module, so dlsym finds it and calling it works (agents/31 §5.7).
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

struct __attribute__((visibility("default"))) S {
  [[clang::cbc(native)]] S(int x);
  int v;
};
S::S(int x) : v(x + 1) {}

int main() {
  void *p = dlsym(RTLD_DEFAULT, "_ZN1SC1Ei");
  if (!p) { puts("FAIL: _ZN1SC1Ei not exported"); return 1; }
  alignas(S) char buf[sizeof(S)];
  memset(buf, 0, sizeof buf);
  reinterpret_cast<void (*)(void *, int)>(p)(buf, 41);
  if (reinterpret_cast<S *>(buf)->v != 42) { puts("FAIL: wrong result"); return 1; }
  puts("OK");
  return 0;
}
