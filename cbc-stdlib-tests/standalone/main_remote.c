/* Remote-CBC scenario: the host ELF is shipped with the app, the CBC is read at run time and registered. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct CbcDlsym { void *ctx; void *(*find)(void *, const char *, char *); } CbcDlsym;
extern int engine_preset_in_library_resolver(CbcDlsym *, void *);
extern int engine_add_cbc_buffer(const void *, size_t, CbcDlsym);
extern int engine_load(void);

static int twice(int x) { return 2 * x; }

int main(int argc, char **argv) {
  void *host = dlopen(argv[1], RTLD_NOW);
  if (!host) { printf("dlopen: %s\n", dlerror()); return 1; }
  FILE *f = fopen(argv[2], "rb");
  if (!f) return 2;
  fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
  void *bytes = malloc(n);
  if (fread(bytes, 1, n, f) != (size_t)n) return 3;
  fclose(f);
  CbcDlsym r;
  if (engine_preset_in_library_resolver(&r, host)) return 4;
  int st = engine_add_cbc_buffer(bytes, n, r);
  if (st) { printf("add: %d\n", st); return 5; }
  st = engine_load();
  if (st) { printf("load: %d\n", st); return 6; }
  ((void (*)(void))dlsym(host, "__cbc_lib_start"))();
  int (*add)(int, int) = dlsym(host, "a_add");
  int (*apply)(int (*)(int), int) = dlsym(host, "a_apply");
  if (add(1, 2) != 103 || apply(twice, 20) != 41) { printf("FAILED\n"); return 7; }
  printf("OK\n");
  return 0;
}
