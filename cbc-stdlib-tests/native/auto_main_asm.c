int main(void) {
#if defined(__x86_64__)
  __asm__ volatile("nop");
#else
  __asm__ volatile("nop");
#endif
  return 0;
}
