/* The CBC side of the ABI-parity corpus: every function compiled as CBC (symbols c_*), and a caller of each through a
   function pointer (c_via_*), so that CBC code calls native code and CBC code through the same pointer type. */
#define P c_
#include "funcs.h"
#include "cases.h"

#define X(name, ret, params, args) \
  __attribute__((noinline)) ret c_via_##name(ret(*fp) params) { return fp args; } \
  ret (*c_addr_##name(void)) params { return c_##name; }
CASES(X)
#undef X
