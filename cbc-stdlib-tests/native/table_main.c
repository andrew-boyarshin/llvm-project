// The product's native symbols through the table (agents/34): a native comparator whose address is passed to qsort, a
// native variable written by native code, read and written by CBC, and read again by native code (a PIE executable
// needs no copy relocation: the table entry is the address).
#include <stdio.h>
#include <stdlib.h>
extern int nat_cmp(const void *, const void *);
extern int nat_calls;
extern int nat_read(void);
extern int nat_in_archive(int);
int main(void) {
  int bad = 0, a[] = {5, 3, 9, 1, 7};
  qsort(a, 5, sizeof a[0], nat_cmp);
  for (int i = 1; i < 5; i++)
    if (a[i - 1] > a[i]) bad = 1;
  if (nat_calls == 0) { puts("FAIL native data not written by native code"); bad = 1; }
  nat_calls = 1000;
  if (nat_read() != 1000) { puts("FAIL native code does not see CBC's write"); bad = 1; }
  if (nat_in_archive(21) != 42) { puts("FAIL archive member"); bad = 1; }
  puts(bad ? "FAILED" : "OK");
  return bad;
}
