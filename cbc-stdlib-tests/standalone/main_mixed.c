/* A process that hosts the Cangjie runtime and also runs C++/C CBC: the CBC library is called from an OS thread and
   from a cjthread (where Linux/Android run native code on the cjthread's own stack, 2 MiB here like CJMP-Engine). */
#define _GNU_SOURCE
#include "cj-interface.h"
#include <pthread.h>
#include <stdint.h>
#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>

extern int InitCJRuntime(struct RuntimeParam *param);
extern void *RunCJTask(const void *func, void *args);
extern int GetTaskRet(const void *handle, void **ret);

static int (*g_add)(int, int);
static int (*g_sort)(void);
static int (*g_apply)(int (*)(int), int);
static int twice(int x) { return 2 * x; }

/* runs on a cjthread */
static int g_on_os_stack = -1;

static long task(void) {
  long bad = 0;
  {
    pthread_attr_t a; void *lo; size_t sz; char here;
    pthread_getattr_np(pthread_self(), &a); pthread_attr_getstack(&a, &lo, &sz);
    g_on_os_stack = (uintptr_t)&here >= (uintptr_t)lo && (uintptr_t)&here < (uintptr_t)lo + sz;
  }
  for (int i = 0; i < 1000; i++) {
    if (g_add(i, 1) != i + 101) bad++;
    if (g_apply(twice, i) != 2 * i + 1) bad++;
  }
  if (g_sort() != 1) bad++;
  return bad;
}

int main(int argc, char **argv) {
  struct RuntimeParam p = {
      .heapParam = {.regionSize = 64, .heapSize = 2 * 1024 * 1024, .exemptionThreshold = 0.8, .heapUtilization = 0.8, .heapGrowth = 0.15},
      .logParam = {.logLevel = RTLOG_ERROR},
      .coParam = {.thStackSize = 2 * 1024, .coStackSize = 2 * 1024, .processorNum = 2},
  };
  if (InitCJRuntime(&p) != 0) { printf("InitCJRuntime failed\n"); return 1; }
  void *h = dlopen(argv[1], RTLD_NOW);
  if (!h) { printf("dlopen: %s\n", dlerror()); return 2; }
  g_add = dlsym(h, "a_add");
  g_sort = dlsym(h, "a_sort_check");
  g_apply = dlsym(h, "a_apply");
  int fails = 0;
  if (g_add(1, 2) != 103) { printf("FAIL OS-thread call\n"); fails++; }
  void *t = RunCJTask((const void *)task, NULL);
  long ret = -1;
  if (!t || GetTaskRet(t, (void **)&ret) != 0) { printf("FAIL cjthread task did not run\n"); fails++; }
  else if (ret != 0) { printf("FAIL cjthread calls: %ld bad\n", ret); fails++; }
  if (g_on_os_stack != 0) { printf("FAIL: the task did not run on a cjthread stack (%d)\n", g_on_os_stack); fails++; }
  printf(fails ? "FAILED\n" : "OK\n");
  return fails;
}
