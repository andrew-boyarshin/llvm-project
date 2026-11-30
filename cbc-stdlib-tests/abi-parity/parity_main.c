/* Native side of the ABI-parity corpus. Every case is evaluated four ways and compared with the all-native result:
     native -> CBC     c_f(args)
     CBC -> native     c_via_f(n_f)
     CBC -> CBC (ptr)  c_via_f(c_f)       (the pointer is a trampoline; CBC enters it directly)
     native -> CBC (ptr) c_addr_f()(args)  (a CBC function pointer called by native code) */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define P n_
#include "funcs.h"
#include "cases.h"

#define DECLARE_C(name, ret, params, args) \
  extern ret c_##name params; \
  extern ret c_via_##name(ret(*fp) params); \
  extern ret (*c_addr_##name(void)) params;
CASES(DECLARE_C)

static int failures;

#define RUN(name, ret, params, args) \
  do { \
    if (getenv("TRACE")) fprintf(stderr, "case %s\n", #name); \
    ret base = n_##name args; \
    ret r1 = c_##name args; \
    ret r2 = c_via_##name(n_##name); \
    ret r3 = c_via_##name(c_##name); \
    ret r4 = (c_addr_##name())args; \
    const char *bad = memcmp(&base, &r1, sizeof base) ? "native->CBC" \
                    : memcmp(&base, &r2, sizeof base) ? "CBC->native" \
                    : memcmp(&base, &r3, sizeof base) ? "CBC->CBC via pointer" \
                    : memcmp(&base, &r4, sizeof base) ? "native->CBC via pointer" : 0; \
    if (bad) { printf("FAIL %-12s %s\n", #name, bad); failures++; } \
  } while (0);

int main(void) {
  CASES(RUN)
  printf(failures ? "FAILED (%d)\n" : "OK\n", failures);
  return failures != 0;
}
