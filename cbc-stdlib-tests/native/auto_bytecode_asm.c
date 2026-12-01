[[clang::cbc(bytecode)]] long f(long a) {
#if defined(__x86_64__)
  __asm__("addq $1, %0" : "+r"(a));
#else
  __asm__("add %0, %0, #1" : "+r"(a));
#endif
  return a;
}
int main(void) { return (int)f(0) - 1; }
