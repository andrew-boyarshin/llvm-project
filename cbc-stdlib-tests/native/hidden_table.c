// Calls, address-taken calls and data accesses of hidden native symbols (agents/34).
#include <stdio.h>
extern int nat_hidden_add(int);
extern int nat_hidden_data;
static int apply(int (*f)(int), int x) { return f(x); }
int main(void) {
  int bad = 0;
  if (nat_hidden_add(1) != 8) { puts("FAIL call"); bad = 1; }
  if (apply(nat_hidden_add, 2) != 9) { puts("FAIL address"); bad = 1; }
  if (nat_hidden_data != 35) { puts("FAIL data read"); bad = 1; }
  nat_hidden_data = 5;
  if (nat_hidden_data != 5) { puts("FAIL data write"); bad = 1; }
  puts(bad ? "FAILED" : "OK");
  return bad;
}
