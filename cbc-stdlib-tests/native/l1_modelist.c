// Native-ness comes from the mode list, not from the source.
long listed_add(long a, long b) {
#if defined(__x86_64__)
  __asm__("addq %1, %0" : "+r"(a) : "r"(b));
#else
  __asm__("add %0, %0, %1" : "+r"(a) : "r"(b));
#endif
  return a;
}
int main(void) { return listed_add(40, 2) == 42 ? 0 : 1; }
