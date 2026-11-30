#include <pthread.h>
#include <stddef.h>
/* A CBC shared library: exported functions, a callback taker and static state. */
static int counter = 100;

int a_add(int x, int y) { return x + y + counter; }

int a_apply(int (*f)(int), int v) { return f(v) + 1; }

typedef int (*binop)(int, int);
static int mul(int a, int b) { return a * b; }
binop a_get_mul(void) { return mul; }

double a_scale(double d, int n) { return d * n; }

long a_sum10(long a, long b, long c, long d, long e, long f, long g, long h, long i, long j) {
  return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * i + 10 * j;
}

extern void qsort(void *, size_t, size_t, int (*)(const void *, const void *));
static int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

int a_sort_check(void) {
  int v[] = {5, 3, 9, 1, 7};
  qsort(v, 5, sizeof v[0], cmp);
  return v[0] == 1 && v[4] == 9;
}

static void *worker(void *p) {
  *(int *)p += 5;
  return p;
}

/* A thread started by the CBC itself runs a CBC function. */
int a_thread_check(void) {
  int v = 1;
  pthread_t t;
  if (pthread_create(&t, 0, worker, &v))
    return 0;
  pthread_join(t, 0);
  return v == 6;
}
