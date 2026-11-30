/* CBC executable that calls into a CBC shared library (another image) and back. */
#include <stdio.h>
extern int a_add(int, int);
extern int a_apply(int (*)(int), int);
static int inc(int x) { return x + 1; }
int main(void) {
  if (a_add(1, 2) != 103) return 1;
  if (a_apply(inc, 9) != 11) return 2;
  printf("OK\n");
  return 0;
}
