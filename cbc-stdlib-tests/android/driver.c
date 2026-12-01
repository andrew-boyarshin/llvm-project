#include <dlfcn.h>
#include <stdio.h>
int main(int argc, char **argv) {
  void *h = dlopen(argv[1], RTLD_NOW);
  if (!h) { printf("dlopen: %s\n", dlerror()); return 100; }
  int (*m)(int, char **) = dlsym(h, "cbc_test_main"); if (!m) m = dlsym(h, "_Z13cbc_test_mainv"); if (!m) m = dlsym(h, "_Z13cbc_test_mainiPPc");
  if (!m) { printf("no cbc_test_main\n"); return 101; }
  return m(argc - 1, argv + 1);
}
