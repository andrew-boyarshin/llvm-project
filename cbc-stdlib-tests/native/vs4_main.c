// Executable product with a version script (agents/36 D1 step 4): the CBC code uses both native symbols; the script
// exports only nat_pub, and the wrap's own symbols must still be reachable for the engine.
#include <stdio.h>
extern int nat_pub(int);
extern int nat_priv(int);
int main(void) {
  if (nat_pub(1) != 2 || nat_priv(1) != 3) { puts("FAIL"); return 1; }
  puts("OK");
  return 0;
}
