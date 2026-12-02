// Native part of table_main.c (built with -fno-cbc, once with default and once with hidden visibility).
int nat_calls;
int nat_cmp(const void *x, const void *y) {
  nat_calls++;
  int a = *(const int *)x, b = *(const int *)y;
  return (a > b) - (a < b);
}
int nat_read(void) { return nat_calls; }
