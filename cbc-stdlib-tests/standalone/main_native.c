/* Native program (not CBC) that uses a CBC shared library whose CBC is embedded in the ELF. */
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

static int twice(int x) { return 2 * x; }

static int (*g_add)(int, int);
static int g_bad;
static void *hammer(void *arg) {
  for (int i = 0; i < 2000; i++)
    if (g_add(i, 1) != i + 101) g_bad++;
  return arg;
}

int main(int argc, char **argv) {
  void *h = dlopen(argv[1], RTLD_NOW);
  if (!h) { printf("dlopen: %s\n", dlerror()); return 1; }
  int (*add)(int, int) = dlsym(h, "a_add");
  int (*apply)(int (*)(int), int) = dlsym(h, "a_apply");
  void *(*get_mul)(void) = dlsym(h, "a_get_mul");
  double (*scale)(double, int) = dlsym(h, "a_scale");
  long (*sum10)(long, long, long, long, long, long, long, long, long, long) = dlsym(h, "a_sum10");
  int (*sort_check)(void) = dlsym(h, "a_sort_check");
  if (!add || !apply || !get_mul || !scale || !sum10 || !sort_check) { printf("missing symbol\n"); return 2; }
  int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
  CHECK(add(1, 2) == 103);
  CHECK(apply(twice, 20) == 41);   /* native callback called by CBC */
  int (*mul)(int, int) = get_mul();
  CHECK(mul(6, 7) == 42);          /* CBC function pointer called by native code */
  CHECK(scale(1.5, 4) == 6.0);
  CHECK(sum10(1, 2, 3, 4, 5, 6, 7, 8, 9, 10) == 385);
  CHECK(sort_check() == 1);
  int (*thread_check)(void) = dlsym(h, "a_thread_check");
  CHECK(thread_check && thread_check() == 1);
  /* native threads entering CBC concurrently: one thread block each */
  g_add = add;
  pthread_t th[4];
  for (int i = 0; i < 4; i++) pthread_create(&th[i], 0, hammer, 0);
  for (int i = 0; i < 4; i++) pthread_join(th[i], 0);
  CHECK(g_bad == 0);
  /* the CBC and the runtime-free engine must be the only things in the process */
  FILE *f = fopen("/proc/self/maps", "r");
  char l[512];
  while (fgets(l, sizeof l, f)) if (strstr(l, "cangjie-runtime")) { printf("FAIL: runtime mapped\n"); fails++; break; }
  fclose(f);
  printf(fails ? "FAILED\n" : "OK\n");
  return fails;
}
